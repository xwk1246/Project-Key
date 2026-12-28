#!/usr/bin/env python3
"""Writes a train.py model as sentence.bin for core/engine/SentenceModel.

Usage:
  export.py <model dir> <sentence.bin> [--quant fp16|int8|q4] [--flags N]
  export.py --convert-v1-to-v2 <in_v1.bin> <out_v2.bin> [--flags N]

Formats (little endian):
  PKSM0001 (FP16):
    magic "PKSM0001", uint32[5] (vocab, layers, heads, embd, context),
    uint32[vocab] code points, then float16 tensors in SentenceModel order.

  PKSM0002 (per-row symmetric INT8):
    magic "PKSM0002", uint32[6] (vocab, layers, heads, embd, context, flags),
    uint32[vocab] code points, then tensors in the same order:
      - 1D vectors (positionEmbedding, ln*, biases): raw float32
      - 2D matrices (tokenEmbedding, attnW, projW, fcW, fcProjW):
          float32 scales[rows] followed by int8 data[rows * cols],
          where original ~= int8 * scale and scale = max(|row|) / 127.0.

  PKSM0003 (Group-32 symmetric INT4 transformer layers, INT8 tokenEmbedding):
    magic "PKSM0003", uint32[6] (vocab, layers, heads, embd, context, flags),
    same tensor order as PKSM0002; tokenEmbedding stays per-row INT8, while
    attnW/projW/fcW/fcProjW use PKBM0002 Group-32 INT4 blocks (18 B / 32 cols).
"""
import argparse
import json
import struct
from pathlib import Path

import numpy as np
from model_source import model_source

MAGIC_V1 = b"PKSM0001"
MAGIC_V2 = b"PKSM0002"
MAGIC_V3 = b"PKSM0003"
FLAG_SELF_NORMALIZED = 1 << 1
INT8_MAX = 127.0


def pack_q4_g32(w_f32):
    """Pack a 2D float32 matrix [rows, cols] into Group-32 symmetric INT4 blocks (18 B / 32 cols)."""
    arr = np.asarray(w_f32, dtype=np.float32)
    rows, cols = arr.shape
    if cols % 32 != 0:
        raise ValueError(f"cols={cols} must be a multiple of 32")
    groups = cols // 32
    g = arr.reshape(rows, groups, 32)
    max_abs = np.max(np.abs(g), axis=2, keepdims=True)
    scale_f16 = np.maximum(max_abs / 7.0, 1e-7).astype(np.float16)
    scale = scale_f16.astype(np.float32)
    q = np.clip(np.rint(g / scale), -7, 7).astype(np.int16) + 8
    lo = q[:, :, :16].astype(np.uint8)
    hi = q[:, :, 16:].astype(np.uint8)
    packed = lo | (hi << 4)
    scale_bytes = scale_f16.reshape(rows, groups, 1).view(np.uint8)
    return np.concatenate([scale_bytes, packed], axis=2).tobytes()


def quantize_per_row_int8(matrix_f32):
    """Quantize a 2D float32 array [rows, cols] into (scales[rows], int8[rows, cols])."""
    arr = np.asarray(matrix_f32, dtype=np.float32)
    if not (arr.ndim == 2):
        raise AssertionError(f"expected 2D matrix, got shape {arr.shape}")
    row_max = np.max(np.abs(arr), axis=1)
    scales = np.where(row_max > 0.0, row_max / INT8_MAX, 1.0).astype("<f4")
    quantized = np.clip(np.rint(arr / scales[:, None]), -INT8_MAX, INT8_MAX).astype(np.int8)
    return scales, quantized


def write_v2_from_tensors(out_path, vocab, layers, heads, embd, context, codepoints, tensors, flags=0, self_norm_logz=None, q4=False):
    """Write PKSM0002 (INT8) or PKSM0003 (Group-32 INT4 transformer layers, INT8 tokenEmbedding)."""
    if self_norm_logz is not None:
        flags |= FLAG_SELF_NORMALIZED
    if q4 and embd % 32 != 0:
        raise ValueError(f"PKSM0003 requires embd % 32 == 0, got {embd}")
    with Path(out_path).open("wb") as out:
        out.write(MAGIC_V3 if q4 else MAGIC_V2)
        out.write(struct.pack("<6I", vocab, layers, heads, embd, context, flags))
        out.write(np.asarray(codepoints, dtype="<u4").tobytes())
        first_matrix = True
        for is_matrix, arr in tensors:
            if is_matrix:
                if q4 and not first_matrix:
                    out.write(pack_q4_g32(arr))
                else:
                    scales, q = quantize_per_row_int8(arr)
                    out.write(scales.tobytes())
                    out.write(q.tobytes())
                first_matrix = False
            else:
                out.write(np.asarray(arr, dtype="<f4").tobytes())
        if (flags & FLAG_SELF_NORMALIZED) != 0:
            if self_norm_logz is None:
                raise ValueError("FLAG_SELF_NORMALIZED requires self_norm_logz value")
            out.write(struct.pack("<f", float(self_norm_logz)))


def convert_v1_to_v2(in_path, out_path, flags=0):
    """Convert an existing PKSM0001 FP16 sentence.bin into PKSM0002 per-row INT8."""
    blob = Path(in_path).read_bytes()
    if blob[:8] != MAGIC_V1:
        raise ValueError(f"{in_path}: expected PKSM0001 magic, got {blob[:8]!r}")
    vocab, layers, heads, embd, context = struct.unpack_from("<5I", blob, 8)
    offset = 28
    codepoints = np.frombuffer(blob, dtype="<u4", count=vocab, offset=offset)
    offset += vocab * 4

    def take_f16(count):
        nonlocal offset
        arr = np.frombuffer(blob, dtype="<f2", count=count, offset=offset).astype(np.float32)
        offset += count * 2
        return arr

    tensors = []
    tensors.append((True, take_f16(vocab * embd).reshape(vocab, embd)))
    tensors.append((False, take_f16(context * embd)))
    for _ in range(layers):
        tensors.append((False, take_f16(embd)))
        tensors.append((False, take_f16(embd)))
        tensors.append((True, take_f16(embd * 3 * embd).reshape(embd, 3 * embd)))
        tensors.append((False, take_f16(3 * embd)))
        tensors.append((True, take_f16(embd * embd).reshape(embd, embd)))
        tensors.append((False, take_f16(embd)))
        tensors.append((False, take_f16(embd)))
        tensors.append((False, take_f16(embd)))
        tensors.append((True, take_f16(embd * 4 * embd).reshape(embd, 4 * embd)))
        tensors.append((False, take_f16(4 * embd)))
        tensors.append((True, take_f16(4 * embd * embd).reshape(4 * embd, embd)))
        tensors.append((False, take_f16(embd)))
    tensors.append((False, take_f16(embd)))
    tensors.append((False, take_f16(embd)))
    if not (offset == len(blob)):
        raise AssertionError(f"unexpected trailing bytes: {len(blob) - offset}")

    write_v2_from_tensors(out_path, vocab, layers, heads, embd, context, codepoints, tensors, flags=flags)
    in_mb = len(blob) / (1024 * 1024)
    out_mb = Path(out_path).stat().st_size / (1024 * 1024)
    print(f"converted {in_path} ({in_mb:.2f} MB) -> {out_path} ({out_mb:.2f} MB, PKSM0002 INT8)")


def export_huggingface(model_dir, out_path, quant="fp16", flags=0, self_norm_logz=None, auto_self_norm=True):
    from transformers import BertTokenizerFast, GPT2LMHeadModel

    source, revision = model_source(model_dir)
    model = GPT2LMHeadModel.from_pretrained(source, revision=revision, local_files_only=True, trust_remote_code=False, use_safetensors=True)
    tokenizer = BertTokenizerFast.from_pretrained(source, revision=revision, local_files_only=True, trust_remote_code=False)
    config = model.config
    if not (config.activation_function == "gelu_new" and config.tie_word_embeddings):
        raise AssertionError("Failed check: config.activation_function == 'gelu_new' and config.tie_word_embeddings")
    vocab = [0] * config.vocab_size
    for token, idx in tokenizer.get_vocab().items():
        if len(token) == 1:
            vocab[idx] = ord(token)
    state = model.state_dict()
    specs = [("transformer.wte.weight", True), ("transformer.wpe.weight", False)]
    for layer in range(config.n_layer):
        prefix = f"transformer.h.{layer}."
        specs += [
            (prefix + "ln_1.weight", False),
            (prefix + "ln_1.bias", False),
            (prefix + "attn.c_attn.weight", True),
            (prefix + "attn.c_attn.bias", False),
            (prefix + "attn.c_proj.weight", True),
            (prefix + "attn.c_proj.bias", False),
            (prefix + "ln_2.weight", False),
            (prefix + "ln_2.bias", False),
            (prefix + "mlp.c_fc.weight", True),
            (prefix + "mlp.c_fc.bias", False),
            (prefix + "mlp.c_proj.weight", True),
            (prefix + "mlp.c_proj.bias", False),
        ]
    specs += [("transformer.ln_f.weight", False), ("transformer.ln_f.bias", False)]

    total_weights = sum(state[name].numel() for name, _ in specs)
    if quant == "fp16":
        with Path(out_path).open("wb") as out:
            out.write(MAGIC_V1)
            out.write(struct.pack("<5I", config.vocab_size, config.n_layer, config.n_head, config.n_embd, config.n_positions))
            out.write(np.asarray(vocab, dtype="<u4").tobytes())
            for name, _ in specs:
                out.write(state[name].detach().float().numpy().astype("<f2").tobytes())
    elif quant in ("int8", "q4"):
        if self_norm_logz is None and auto_self_norm:
            sn_path = Path(model_dir) / "self_norm.json"
            if sn_path.exists():
                sn_meta = json.loads(sn_path.read_text(encoding="utf-8"))
                self_norm_logz = float(sn_meta["log_z_const"])
        tensors = [(is_mat, state[name].detach().float().numpy()) for name, is_mat in specs]
        write_v2_from_tensors(
            out_path,
            config.vocab_size,
            config.n_layer,
            config.n_head,
            config.n_embd,
            config.n_positions,
            vocab,
            tensors,
            flags=flags,
            self_norm_logz=self_norm_logz,
            q4=(quant == "q4"),
        )
        if self_norm_logz is not None:
            print(f"self_norm logZ={self_norm_logz:.4f}")
    else:
        raise ValueError(f"unsupported quant: {quant}")
    print(f"{out_path}: {total_weights / 1e6:.1f}M weights ({quant})")


def main():
    parser = argparse.ArgumentParser(description="Export GPT-2 sentence model to PKSM0001 (FP16), PKSM0002 (INT8), or PKSM0003 (Q4)")
    parser.add_argument("src", help="HuggingFace model dir, or PKSM0001 .bin when --convert-v1-to-v2 is set")
    parser.add_argument("out", help="destination sentence.bin path")
    parser.add_argument("--quant", choices=("fp16", "int8", "q4"), default="fp16")
    parser.add_argument("--flags", type=int, default=0)
    parser.add_argument("--self-norm-logz", type=float, default=None, help="override logZ constant for PKSM0002 self-norm")
    parser.add_argument("--no-self-norm", action="store_true", help="ignore self_norm.json when exporting INT8")
    parser.add_argument("--convert-v1-to-v2", action="store_true")
    args = parser.parse_args()
    if args.convert_v1_to_v2:
        convert_v1_to_v2(args.src, args.out, flags=args.flags)
    else:
        export_huggingface(
            args.src,
            args.out,
            quant=args.quant,
            flags=args.flags,
            self_norm_logz=args.self_norm_logz,
            auto_self_norm=not args.no_self_norm,
        )


if __name__ == "__main__":
    main()
