#!/usr/bin/env python3
"""Trains a character-level GPT-2 on prepare.py's output.

Usage: train.py <data dir> <out dir> --size tiny|small|medium [--epochs N]
                [--margin-loss W] [--distill-teacher DIR] [--init DIR --lr RATE]

Saves a model and tokenizer that transformers' Auto classes load, so
tools/corpus-evaluator/rerank.py can score with it. The tokenizer is
BertTokenizerFast on prepare.py's vocabulary: it splits Han text into single
characters and wraps each text in [CLS] ... [SEP], as the training data is.
"""
import argparse
import json
import math
import time
from pathlib import Path

import numpy as np
import torch
import torch.nn.functional as F
from model_source import model_source
from transformers import BertTokenizerFast, GPT2Config, GPT2LMHeadModel

SIZES = {
    "tiny": dict(n_embd=256, n_layer=4, n_head=4),
    "micro": dict(n_embd=320, n_layer=4, n_head=4),
    "small": dict(n_embd=384, n_layer=6, n_head=6),
    "medium": dict(n_embd=512, n_layer=8, n_head=8),
}
CONTEXT = 64  # evaluation sentences are 5 to 16 characters
BATCH = 256   # 512 needs 15 GiB of logits and gradients, past a 12 GB card
PEAK_LR, WARMUP = 1e-3, 1000
VALID_BATCHES = 50
DEFAULT_MARGIN = 1.0
DEFAULT_DISTILL_TEMP = 2.0


def sample_batches(data, generator, device, batch=BATCH, context=CONTEXT):
    starts = torch.randint(len(data) - context, (batch,), generator=generator).numpy()
    return torch.from_numpy(np.stack([data[s:s + context] for s in starts]).astype(np.int64)).to(device)


def compute_margin_loss(logits, labels, margin=DEFAULT_MARGIN):
    """Contrastive top-hard-negative ranking margin loss on next-token logits.

    Pushes the gold next-character logit above the strongest competing character
    logit by at least `margin`, directly sharpening homophone / confuser separation.
    """
    shift_logits = logits[:, :-1, :].contiguous()
    shift_labels = labels[:, 1:].contiguous()
    gold_logits = shift_logits.gather(-1, shift_labels.unsqueeze(-1)).squeeze(-1)
    masked = shift_logits.scatter(-1, shift_labels.unsqueeze(-1), float("-inf"))
    hardest_neg = masked.max(dim=-1).values
    return F.relu(margin - (gold_logits - hardest_neg)).mean()


def compute_distill_loss(student_logits, teacher_logits, temperature=DEFAULT_DISTILL_TEMP):
    """KL divergence soft-label distillation from a larger teacher model (true per-token mean)."""
    s = student_logits[:, :-1, :].reshape(-1, student_logits.size(-1)).float()
    t = teacher_logits[:, :-1, :].reshape(-1, teacher_logits.size(-1)).float()
    log_p = F.log_softmax(s / temperature, dim=-1)
    q = F.softmax(t / temperature, dim=-1)
    return F.kl_div(log_p, q, reduction="batchmean") * (temperature ** 2)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("data")
    parser.add_argument("out")
    parser.add_argument("--size", choices=SIZES, required=True)
    parser.add_argument("--epochs", type=float, default=2)
    parser.add_argument("--context", type=int, default=CONTEXT, help="GPT-2 context window length")
    parser.add_argument("--batch", type=int, default=BATCH, help="training batch size")
    parser.add_argument("--grad-accum", type=int, default=1, help="gradient accumulation micro-steps per optimizer step")
    parser.add_argument("--margin-loss", type=float, default=0.0, help="weight for contrastive margin ranking loss")
    parser.add_argument("--margin", type=float, default=DEFAULT_MARGIN)
    parser.add_argument("--self-norm", type=float, default=0.0, help="Devlin 2014 / Chen 2016 variance-regularized logZ penalty weight")
    parser.add_argument("--distill-teacher", help="teacher model directory for KL soft-label distillation")
    parser.add_argument("--distill-alpha", type=float, default=0.5, help="weight of teacher KL loss when distilling")
    parser.add_argument("--distill-temp", type=float, default=DEFAULT_DISTILL_TEMP)
    parser.add_argument("--init", help="model directory to go on training from, instead of from nothing (use a smaller --lr)")
    parser.add_argument("--lr", type=float, default=PEAK_LR, help="peak learning rate")
    args = parser.parse_args()

    device = "cuda" if torch.cuda.is_available() else "cpu"
    if device == "cuda":
        torch.backends.cuda.matmul.allow_tf32 = True
        torch.backends.cudnn.allow_tf32 = True
    train = np.memmap(f"{args.data}/train.bin", dtype=np.uint16, mode="r")
    valid = np.memmap(f"{args.data}/valid.bin", dtype=np.uint16, mode="r")
    tokenizer = BertTokenizerFast(f"{args.data}/vocab.txt", do_lower_case=False)
    config = GPT2Config(
        vocab_size=len(tokenizer),
        n_positions=args.context,
        bos_token_id=tokenizer.cls_token_id,
        eos_token_id=tokenizer.sep_token_id,
        pad_token_id=tokenizer.pad_token_id,
        **SIZES[args.size],
    )

    def load_checkpoint(path):
        source, revision = model_source(path)
        return GPT2LMHeadModel.from_pretrained(
            source, revision=revision, local_files_only=True, trust_remote_code=False, use_safetensors=True
        ).to(device)

    model = load_checkpoint(args.init) if args.init else GPT2LMHeadModel(config).to(device)
    print(f"{sum(p.numel() for p in model.parameters()) / 1e6:.1f}M parameters")

    teacher = None
    if args.distill_teacher:
        teacher = load_checkpoint(args.distill_teacher).eval()
        for param in teacher.parameters():
            param.requires_grad_(False)
        print(f"distilling from teacher: {args.distill_teacher} (alpha={args.distill_alpha}, T={args.distill_temp})")

    steps = max(1, int(args.epochs * len(train) / (args.batch * args.grad_accum * args.context)))
    decay = [p for p in model.parameters() if p.dim() >= 2]
    rest = [p for p in model.parameters() if p.dim() < 2]
    log_z_const = None
    if args.self_norm > 0:
        log_z_const = torch.nn.Parameter(torch.tensor(math.log(len(tokenizer)), device=device))
        rest.append(log_z_const)
    optimizer = torch.optim.AdamW(
        [{"params": decay, "weight_decay": 0.1}, {"params": rest, "weight_decay": 0}],
        lr=args.lr,
        betas=(0.9, 0.95),
        fused=(device == "cuda"),
    )
    schedule = torch.optim.lr_scheduler.LambdaLR(
        optimizer,
        lambda step: min(1, (step + 1) / WARMUP) * (0.1 + 0.45 * (1 + math.cos(math.pi * min(1, step / steps)))),
    )
    generator, fixed = torch.Generator().manual_seed(0), torch.Generator()

    def validate():
        model.eval()
        fixed.manual_seed(1)
        losses = []
        logz_vals = []
        with torch.no_grad(), torch.autocast(device, dtype=torch.bfloat16, enabled=(device == "cuda")):
            for _ in range(VALID_BATCHES):
                x = sample_batches(valid, fixed, device, args.batch, args.context)
                out = model(x, labels=x)
                losses.append(out.loss.item())
                if args.self_norm > 0:
                    lz = torch.logsumexp(out.logits[:, :-1, :].float(), dim=-1)
                    logz_vals.append(lz)
        model.train()
        mean_ce = sum(losses) / len(losses)
        if args.self_norm > 0:
            all_lz = torch.cat([z.reshape(-1) for z in logz_vals])
            return mean_ce, all_lz.mean().item(), all_lz.std(unbiased=False).item()
        return mean_ce, None, None

    started = time.time()
    val_lz_mean, val_lz_std = None, None
    for step in range(steps):
        loss_val = 0.0
        for _ in range(args.grad_accum):
            x = sample_batches(train, generator, device, args.batch, args.context)
            with torch.autocast(device, dtype=torch.bfloat16, enabled=(device == "cuda")):
                out = model(x, labels=x)
                loss = out.loss
                if teacher is not None:
                    with torch.no_grad():
                        teacher_logits = teacher(x).logits
                    distill = compute_distill_loss(out.logits, teacher_logits, temperature=args.distill_temp)
                    loss = (1.0 - args.distill_alpha) * loss + args.distill_alpha * distill
                if args.margin_loss > 0:
                    loss = loss + args.margin_loss * compute_margin_loss(out.logits, x, margin=args.margin)
                if args.self_norm > 0:
                    log_z = torch.logsumexp(out.logits[:, :-1, :].float(), dim=-1)
                    loss = loss + args.self_norm * ((log_z - log_z_const) ** 2).mean()
            loss_val += loss.item() / args.grad_accum
            (loss / args.grad_accum).backward()
        torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
        optimizer.step()
        schedule.step()
        optimizer.zero_grad(set_to_none=True)
        if step % 1000 == 0 or step == 200 or step == steps - 1:
            val_ce, val_lz_mean, val_lz_std = validate()
            lz_str = f" logZ {val_lz_mean:.3f}±{val_lz_std:.3f}" if val_lz_mean is not None else ""
            print(
                f"step {step}/{steps} train {loss_val:.3f} valid {val_ce:.3f}{lz_str} "
                f"{(time.time() - started) / 60:.1f} min",
                flush=True,
            )
            if step % 4000 == 0 and step:  # a run that is cut short leaves this much
                model.save_pretrained(args.out)
                tokenizer.save_pretrained(args.out)
    model.save_pretrained(args.out)
    tokenizer.save_pretrained(args.out)
    if args.self_norm > 0:
        if val_lz_mean is None:
            _, val_lz_mean, val_lz_std = validate()
        Path(args.out, "self_norm.json").write_text(
            json.dumps(
                {
                    "log_z_const": val_lz_mean,
                    "log_z_param": log_z_const.item(),
                    "log_z_std": val_lz_std,
                    "alpha": args.self_norm,
                },
                indent=2,
            ) + "\n",
            encoding="utf-8",
        )


if __name__ == "__main__":
    main()
