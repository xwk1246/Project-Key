#!/usr/bin/env python3
"""Goes on training a train.py model to tell a sentence from the same keys' other sentences.

Usage: contrast.py <data.txt> <model dir> <out dir> [--steps N] [--batch N] [--lr RATE]
                   [--margin NATS] [--weight W] < sentences
       contrast.py --test

train.py teaches the model which text is likely. An input method asks something
narrower: of the sentences these keys could mean, which one was meant. Here each
sentence (one per line on stdin, cut as prepare.py cuts them; engine_pairs.py's
lines bring their own wrong sentence after a tab) is paired with a
wrong one of the same reading, made by swapping one of its words for another
word of that reading (很難訂位 / 很難定位), likelier words more often. The loss is
train.py's on the right sentence, plus W times how far the right one falls short
of beating the wrong one by the margin.
"""
import argparse
import collections
import math
import random
import sys
import time

from model_source import model_source

MAX_WORD = 4
MAX_LENGTH = 60        # a sentence and its two marks fit train.py's context of 64
WORD_FLOOR, CHAR_FLOOR = -7.0, -5.0  # rarer than this, nobody is offered it in its place
# Written either way: neither is the wrong one.
SAME = [set(group) for group in ("他她它牠祂", "你妳", "台臺", "裡裏", "週周", "嚐嘗", "布佈", "占佔", "才纔", "群羣", "線綫", "著着")]


def confusable(lines):
    """word -> [(another word of one of its readings, weight)], from data.txt's rows."""
    by_reading = collections.defaultdict(dict)
    for line in lines:
        parts = line.split()
        if len(parts) != 3 or not 1 <= len(parts[1]) <= MAX_WORD or not all("一" <= c <= "鿿" for c in parts[1]):
            continue
        score = float(parts[2])
        if score >= (CHAR_FLOOR if len(parts[1]) == 1 else WORD_FLOOR):
            by_reading[parts[0]][parts[1]] = max(score, by_reading[parts[0]].get(parts[1], -99))
    others = collections.defaultdict(dict)
    for words in by_reading.values():
        for word in words:
            for other, score in words.items():
                same = all(a == b or any(a in group and b in group for group in SAME) for a, b in zip(word, other))
                if not same:
                    others[word][other] = max(10 ** score, others[word].get(other, 0))
    return {word: (list(found), list(found.values())) for word, found in others.items()}


def wrong_one(sentence, others, rng):
    """The sentence with one word swapped for another of its reading, or None."""
    for _ in range(8):
        start = rng.randrange(len(sentence))
        for length in range(min(MAX_WORD, len(sentence) - start), 0, -1):
            found = others.get(sentence[start:start + length])
            if found:
                return sentence[:start] + rng.choices(found[0], found[1])[0] + sentence[start + length:]
    return None


def test():
    others = confusable(["ㄉㄧㄥˋ-ㄨㄟˋ 定位 -4", "ㄉㄧㄥˋ-ㄨㄟˋ 訂位 -5", "ㄊㄚ 他 -2", "ㄊㄚ 她 -2", "ㄗㄞˋ 在 -2", "ㄗㄞˋ 再 -3", "ㄗㄞˋ 載 -6"])
    if not (others["訂位"][0] == ["定位"] and "他" not in others and others["在"][0] == ["再"]):
        raise AssertionError("Failed check: others['訂位'][0] == ['定位'] and '他' not in others and (others['在'][0] == ['再'])")
    rng = random.Random(0)
    if not (wrong_one("很難訂位", others, rng) == "很難定位" and wrong_one("他很好", others, rng) is None):
        raise AssertionError("Failed check: wrong_one('很難訂位', others, rng) == '很難定位' and wrong_one('他很好', others, rng) is None")
    print("ok")


def main():
    if "--test" in sys.argv:
        return test()
    import torch
    import torch.nn.functional as F
    from transformers import BertTokenizerFast, GPT2LMHeadModel

    parser = argparse.ArgumentParser()
    parser.add_argument("data")
    parser.add_argument("model")
    parser.add_argument("out")
    parser.add_argument("--steps", type=int, default=12000)
    parser.add_argument("--batch", type=int, default=128, help="pairs of sentences per step")
    parser.add_argument("--lr", type=float, default=3e-4)
    parser.add_argument("--margin", type=float, default=4.0, help="how much likelier (nats) the right sentence must be")
    parser.add_argument("--weight", type=float, default=1.0)
    args = parser.parse_args()

    rng = random.Random(0)
    others = confusable(open(args.data, encoding="utf-8"))
    source, revision = model_source(args.model)
    tokenizer = BertTokenizerFast.from_pretrained(source, revision=revision, local_files_only=True, trust_remote_code=False)
    vocab = tokenizer.get_vocab()
    unk, cls, sep, pad = (vocab[t] for t in ("[UNK]", "[CLS]", "[SEP]", "[PAD]"))
    pairs = []
    for line in sys.stdin:
        sentence, _, given = line.strip().partition("\t")
        if given:  # engine_pairs.py's: the wrong sentence is the engine's own
            if len(sentence) <= MAX_LENGTH:
                pairs.append((sentence, given))
        elif 2 <= len(sentence) <= MAX_LENGTH:
            wrong = wrong_one(sentence, others, rng)
            if wrong:
                pairs.append((sentence, wrong))
    rng.shuffle(pairs)
    print(f"{len(pairs)} pairs, such as {pairs[:3]}", flush=True)

    device = "cuda" if torch.cuda.is_available() else "cpu"
    model = GPT2LMHeadModel.from_pretrained(source, revision=revision, local_files_only=True, trust_remote_code=False, use_safetensors=True).to(device)
    decay = [p for p in model.parameters() if p.dim() >= 2]
    rest = [p for p in model.parameters() if p.dim() < 2]
    optimizer = torch.optim.AdamW([{"params": decay, "weight_decay": 0.1}, {"params": rest, "weight_decay": 0}], lr=args.lr, betas=(0.9, 0.95))
    schedule = torch.optim.lr_scheduler.LambdaLR(
        optimizer, lambda step: min(1, (step + 1) / 500) * (0.1 + 0.45 * (1 + math.cos(math.pi * min(1, step / args.steps)))))

    def encode(sentences):
        width = max(len(s) for s in sentences) + 2
        rows = [[cls] + [vocab.get(c, unk) for c in s] + [sep] + [pad] * (width - 2 - len(s)) for s in sentences]
        return torch.tensor(rows, device=device)

    started = time.time()
    seen = right = 0
    for step in range(args.steps):
        chosen = [pairs[(step * args.batch + i) % len(pairs)] for i in range(args.batch)]
        ids = encode([p[0] for p in chosen] + [p[1] for p in chosen])
        with torch.autocast(device, dtype=torch.bfloat16, enabled=(device == "cuda")):
            logits = model(ids).logits
        # Each sentence's log probability: its characters and its end, not the padding after.
        losses = F.cross_entropy(logits[:, :-1].float().transpose(1, 2), ids[:, 1:], ignore_index=pad, reduction="none")
        log_p = -losses.sum(1)
        gold, wrong = log_p[:args.batch], log_p[args.batch:]
        likelihood = losses[:args.batch].sum() / (ids[:args.batch, 1:] != pad).sum()
        contrast = F.softplus(args.margin - (gold - wrong)).mean()
        loss = likelihood + args.weight * contrast
        loss.backward()
        torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
        optimizer.step()
        schedule.step()
        optimizer.zero_grad(set_to_none=True)
        seen += args.batch
        right += (gold > wrong).sum().item()
        if step % 500 == 0 or step == args.steps - 1:
            print(f"step {step}/{args.steps} likelihood {likelihood.item():.3f} contrast {contrast.item():.3f} "
                  f"right {right / seen:.1%} {(time.time() - started) / 60:.1f} min", flush=True)
            seen = right = 0
    model.save_pretrained(args.out)
    tokenizer.save_pretrained(args.out)


if __name__ == "__main__":
    main()
