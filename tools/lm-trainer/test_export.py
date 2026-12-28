#!/usr/bin/env python3
"""Self-test for tools/lm-trainer/export.py (PKSM0001 -> PKSM0002 INT8 quantization & layout)."""
import struct
import tempfile
from pathlib import Path

import numpy as np
from export import MAGIC_V1, MAGIC_V2, MAGIC_V3, convert_v1_to_v2, quantize_per_row_int8, write_v2_from_tensors
from export_bidir import (
    MAGIC_PKBM1,
    MAGIC_PKBM2,
    convert_pkbm1_to_pkbm2,
    pack_int8_rowwise,
    pack_q4_g32,
)


def make_synthetic_pkbm1(path, vocab=8, layers=1, heads=2, embd=32, context=8):
    rng = np.random.default_rng(11)
    codepoints = [0, 0, 0, 0, 0, ord("測"), ord("試"), ord("好")][:vocab]
    out = bytearray()
    out += MAGIC_PKBM1
    out += struct.pack("<6I", vocab, layers, heads, embd, context, 4)
    out += np.asarray(codepoints, dtype="<u4").tobytes()
    out += pack_int8_rowwise(rng.normal(0.0, 0.25, size=(vocab, embd)).astype(np.float32))
    out += rng.normal(0.0, 0.25, size=(context * embd,)).astype("<f4").tobytes()
    out += rng.normal(0.0, 0.25, size=(2 * embd,)).astype("<f4").tobytes()
    for _ in range(layers):
        for r, c in [(embd, 3 * embd), (embd, embd)]:
            out += pack_int8_rowwise(rng.normal(0.0, 0.25, size=(r, c)).astype(np.float32))
            out += rng.normal(0.0, 0.25, size=(c,)).astype("<f4").tobytes()
        out += rng.normal(0.0, 0.25, size=(2 * embd,)).astype("<f4").tobytes()
        for r, c in [(embd, 4 * embd), (4 * embd, embd)]:
            out += pack_int8_rowwise(rng.normal(0.0, 0.25, size=(r, c)).astype(np.float32))
            out += rng.normal(0.0, 0.25, size=(c,)).astype("<f4").tobytes()
        out += rng.normal(0.0, 0.25, size=(2 * embd,)).astype("<f4").tobytes()
    out += pack_int8_rowwise(rng.normal(0.0, 0.25, size=(embd, embd)).astype(np.float32))
    out += rng.normal(0.0, 0.25, size=(3 * embd + vocab,)).astype("<f4").tobytes()
    Path(path).write_bytes(out)


def make_synthetic_v1(path, vocab=8, layers=1, heads=2, embd=4, context=8):
    rng = np.random.default_rng(42)
    codepoints = [0, 0, 0, 0, 0, ord("測"), ord("試"), ord("好")][:vocab]
    shapes = [
        (vocab, embd),
        (context * embd,),
        (embd,), (embd,), (embd, 3 * embd), (3 * embd,), (embd, embd), (embd,),
        (embd,), (embd,), (embd, 4 * embd), (4 * embd,), (4 * embd, embd), (embd,),
        (embd,), (embd,),
    ]
    with Path(path).open("wb") as out:
        out.write(MAGIC_V1)
        out.write(struct.pack("<5I", vocab, layers, heads, embd, context))
        out.write(np.asarray(codepoints, dtype="<u4").tobytes())
        for shape in shapes:
            arr = rng.normal(0.0, 0.25, size=shape).astype("<f2")
            out.write(arr.tobytes())


def main():
    rng = np.random.default_rng(7)
    mat = rng.normal(0.0, 0.5, size=(16, 32)).astype(np.float32)
    scales, q = quantize_per_row_int8(mat)
    reconstructed = q.astype(np.float32) * scales[:, None]
    max_err = float(np.max(np.abs(mat - reconstructed)))
    assert max_err < 0.02, f"quantization error too large: {max_err}"

    with tempfile.TemporaryDirectory() as tmp:
        v1 = Path(tmp) / "v1.bin"
        v2 = Path(tmp) / "v2.bin"
        make_synthetic_v1(v1)
        try:
            convert_v1_to_v2(v1, v2, flags=3)
        except ValueError as error:
            if "self_norm_logz" not in str(error):
                raise
        else:
            raise AssertionError("Missing normalization constant accepted")
        convert_v1_to_v2(v1, v2, flags=1)
        blob = v2.read_bytes()
        assert blob[:8] == MAGIC_V2
        vocab, layers, heads, embd, context, flags = struct.unpack_from("<6I", blob, 8)
        if (vocab, layers, heads, embd, context, flags) != (8, 1, 2, 4, 8, 1):
            raise AssertionError("Unexpected converted header")

        # Verify PKSM0003 Q4 layout and header (embd=32, 1 layer).
        v3 = Path(tmp) / "v3.bin"
        e3 = 32
        cp3 = [0, 0, 0, 0, 0, ord("測"), ord("試"), ord("好")]
        tensors3 = [
            (True, rng.normal(0.0, 0.25, size=(8, e3)).astype(np.float32)),
            (False, rng.normal(0.0, 0.25, size=(8 * e3,)).astype(np.float32)),
            (False, np.ones(e3, dtype=np.float32)), (False, np.zeros(e3, dtype=np.float32)),
            (True, rng.normal(0.0, 0.25, size=(e3, 3 * e3)).astype(np.float32)), (False, np.zeros(3 * e3, dtype=np.float32)),
            (True, rng.normal(0.0, 0.25, size=(e3, e3)).astype(np.float32)), (False, np.zeros(e3, dtype=np.float32)),
            (False, np.ones(e3, dtype=np.float32)), (False, np.zeros(e3, dtype=np.float32)),
            (True, rng.normal(0.0, 0.25, size=(e3, 4 * e3)).astype(np.float32)), (False, np.zeros(4 * e3, dtype=np.float32)),
            (True, rng.normal(0.0, 0.25, size=(4 * e3, e3)).astype(np.float32)), (False, np.zeros(e3, dtype=np.float32)),
            (False, np.ones(e3, dtype=np.float32)), (False, np.zeros(e3, dtype=np.float32)),
        ]
        write_v2_from_tensors(v3, 8, 1, 2, e3, 8, cp3, tensors3, flags=1, q4=True)
        v3_blob = v3.read_bytes()
        assert v3_blob[:8] == MAGIC_V3
        if struct.unpack_from("<6I", v3_blob, 8) != (8, 1, 2, e3, 8, 1):
            raise AssertionError("Unexpected PKSM0003 header")

        pkbm1 = Path(tmp) / "b1.bin"
        pkbm2 = Path(tmp) / "b2.bin"
        make_synthetic_pkbm1(pkbm1)
        convert_pkbm1_to_pkbm2(pkbm1, pkbm2)
        bblob = pkbm2.read_bytes()
        assert bblob[:8] == MAGIC_PKBM2
        bhdr = struct.unpack_from("<6I", bblob, 8)
        if bhdr != (8, 1, 2, 32, 8, 4):
            raise AssertionError(f"Unexpected PKBM0002 header: {bhdr}")

        # Verify Group-32 Q4 nibble packing order (low nibble = cols 0..15, high nibble = cols 16..31)
        # and exact float16 scale round-trip against C++ SentenceModel.cpp unpack convention.
        q_exact = np.array(
            [
                [(i % 15) - 7 for i in range(64)],
                [((i * 3 + 2) % 15) - 7 for i in range(64)],
            ],
            dtype=np.int16,
        )
        # Ensure each 32-col group hits +-7 so scale_f16 = 0.4375 / 7.0 = 0.0625 exactly in FP16.
        q_exact[:, 0] = 7
        q_exact[:, 32] = -7
        w_exact = q_exact.astype(np.float32) * 0.0625
        packed = pack_q4_g32(w_exact)
        assert len(packed) == 2 * 2 * 18, f"Expected 72 packed bytes, got {len(packed)}"
        for r in range(2):
            for g in range(2):
                off = (r * 2 + g) * 18
                scale = float(np.frombuffer(packed, dtype="<f2", count=1, offset=off)[0])
                assert abs(scale - 0.0625) < 1e-6, f"Unexpected Q4 scale {scale}"
                nibbles = np.frombuffer(packed, dtype=np.uint8, count=16, offset=off + 2)
                lo = (nibbles & 0x0F).astype(np.int16) - 8
                hi = (nibbles >> 4).astype(np.int16) - 8
                got_row = np.concatenate([lo, hi])
                want_row = q_exact[r, g * 32 : (g + 1) * 32]
                assert np.array_equal(got_row, want_row), f"Nibble order mismatch at row={r} grp={g}"
                reconstructed_q4 = got_row.astype(np.float32) * scale
                assert np.allclose(reconstructed_q4, w_exact[r, g * 32 : (g + 1) * 32], atol=1e-6)
    print(f"test_export passed (max INT8 abs error = {max_err:.5f}, PKBM0002 Q4 nibble-order OK)")


if __name__ == "__main__":
    main()
