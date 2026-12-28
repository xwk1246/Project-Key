"""Exports bidirectional masked LM weights to PKBM0002 Group-32 symmetric INT4.

Supports converting either a PKBM0001 INT8 binary or a PyTorch QAT checkpoint (.pt)
into the packed PKBM0002 layout consumed by core/engine/model/SentenceModel.cpp.

Each Group-32 INT4 block (18 bytes) packs 32 contiguous column weights w[0..31]:
  - bytes[0..1]: IEEE-754 float16 scale = max(|w|) / 7.0
  - bytes[2..17]: 16 bytes with low nibble = q[0..15] + 8, high nibble = q[16..31] + 8
"""
import argparse
import hashlib
import struct
from pathlib import Path

import numpy as np
from export import pack_q4_g32, quantize_per_row_int8

MAGIC_PKBM1 = b"PKBM0001"
MAGIC_PKBM2 = b"PKBM0002"
FLAG_BIDIRECTIONAL = 1 << 2


def pack_int8_rowwise(w_f32: np.ndarray) -> bytes:
    scales, q = quantize_per_row_int8(w_f32)
    return scales.tobytes() + q.tobytes()


def convert_pkbm1_to_pkbm2(src: Path, dst: Path) -> None:
    raw = src.read_bytes()
    if raw[:8] != MAGIC_PKBM1:
        raise ValueError(f"{src}: expected {MAGIC_PKBM1!r} header")
    off = 8
    vocab, layers, heads, embd, ctx, flags = struct.unpack_from("<6I", raw, off)
    off += 24
    codepoints = raw[off : off + vocab * 4]
    off += vocab * 4

    out = bytearray()
    out += MAGIC_PKBM2
    out += struct.pack("<6I", vocab, layers, heads, embd, ctx, flags | FLAG_BIDIRECTIONAL)
    out += codepoints

    def take_f32(cnt: int) -> bytes:
        nonlocal off
        chunk = raw[off : off + cnt * 4]
        off += cnt * 4
        return chunk

    def take_i8_as_f32(r: int, c: int) -> np.ndarray:
        nonlocal off
        sc = np.frombuffer(raw, dtype=np.float32, count=r, offset=off).copy()
        off += r * 4
        q = np.frombuffer(raw, dtype=np.int8, count=r * c, offset=off).reshape(r, c).copy()
        off += r * c
        return q.astype(np.float32) * sc[:, None]

    # tokenEmbedding stays per-row INT8; transformer & MLM head weights pack to Group-32 INT4.
    tok_bytes = vocab * 4 + vocab * embd
    out += raw[off : off + tok_bytes]
    off += tok_bytes
    out += take_f32(ctx * embd)
    out += take_f32(embd)
    out += take_f32(embd)

    for _ in range(layers):
        out += pack_q4_g32(take_i8_as_f32(embd, 3 * embd))
        out += take_f32(3 * embd)
        out += pack_q4_g32(take_i8_as_f32(embd, embd))
        out += take_f32(embd)
        out += take_f32(embd)
        out += take_f32(embd)
        out += pack_q4_g32(take_i8_as_f32(embd, 4 * embd))
        out += take_f32(4 * embd)
        out += pack_q4_g32(take_i8_as_f32(4 * embd, embd))
        out += take_f32(embd)
        out += take_f32(embd)
        out += take_f32(embd)

    out += pack_q4_g32(take_i8_as_f32(embd, embd))
    out += take_f32(embd)
    out += take_f32(embd)
    out += take_f32(embd)
    out += take_f32(vocab)
    if off != len(raw):
        raise ValueError(f"parse mismatch: read {off} of {len(raw)} bytes")
    dst.write_bytes(out)


def export_checkpoint_to_pkbm2(src: Path, dst: Path) -> None:
    import torch

    # Tensors and plain values only, plus what meta["codepoints"] is: a uint32 array, from NumPy 1 or 2.
    rebuild = np.empty(0).__reduce__()[0]
    array_types = [np.ndarray, np.dtype, type(np.dtype("<u4"))]
    array_types += [(rebuild, f"numpy.{core}.multiarray._reconstruct") for core in ("core", "_core")]
    with torch.serialization.safe_globals(array_types):
        ckpt = torch.load(src, map_location="cpu", weights_only=True)
    sd = ckpt["state_dict"]
    meta = ckpt["meta"]
    vocab, layers, heads, embd, ctx = meta["vocab"], meta["layers"], meta["heads"], meta["embd"], meta["ctx"]
    flags = meta.get("flags", FLAG_BIDIRECTIONAL) | FLAG_BIDIRECTIONAL
    codepoints = np.asarray(meta["codepoints"], dtype="<u4")

    def arr(name: str) -> np.ndarray:
        return sd[name].detach().float().cpu().numpy()

    out = bytearray()
    out += MAGIC_PKBM2
    out += struct.pack("<6I", vocab, layers, heads, embd, ctx, flags)
    out += codepoints.tobytes()
    out += pack_int8_rowwise(arr("wte.weight"))
    out += arr("wpe.weight").astype("<f4").tobytes()
    out += arr("emb_ln.weight").astype("<f4").tobytes()
    out += arr("emb_ln.bias").astype("<f4").tobytes()
    for layer_idx in range(layers):
        p = f"blocks.{layer_idx}."
        out += pack_q4_g32(arr(p + "attn_w"))
        out += arr(p + "attn_b").astype("<f4").tobytes()
        out += pack_q4_g32(arr(p + "proj_w"))
        out += arr(p + "proj_b").astype("<f4").tobytes()
        out += arr(p + "ln1.weight").astype("<f4").tobytes()
        out += arr(p + "ln1.bias").astype("<f4").tobytes()
        out += pack_q4_g32(arr(p + "fc_w"))
        out += arr(p + "fc_b").astype("<f4").tobytes()
        out += pack_q4_g32(arr(p + "fc_proj_w"))
        out += arr(p + "fc_proj_b").astype("<f4").tobytes()
        out += arr(p + "ln2.weight").astype("<f4").tobytes()
        out += arr(p + "ln2.bias").astype("<f4").tobytes()
    out += pack_q4_g32(arr("head_w"))
    out += arr("head_b").astype("<f4").tobytes()
    out += arr("head_ln.weight").astype("<f4").tobytes()
    out += arr("head_ln.bias").astype("<f4").tobytes()
    out += arr("out_b").astype("<f4").tobytes()
    dst.write_bytes(out)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("src", type=Path, help="PKBM0001 .bin or QAT .pt checkpoint")
    parser.add_argument("dst", type=Path, help="Output PKBM0002 .bin path")
    args = parser.parse_args()
    if args.src.suffix == ".pt":
        export_checkpoint_to_pkbm2(args.src, args.dst)
    else:
        convert_pkbm1_to_pkbm2(args.src, args.dst)
    digest = hashlib.sha256(args.dst.read_bytes()).hexdigest()
    print(f"Wrote {args.dst} ({args.dst.stat().st_size / 1048576:.2f} MiB, sha256={digest})")


if __name__ == "__main__":
    main()
