"""How a character is read where it stands as a word of its own: the counts behind reading-shares.tsv.

Usage: reading_shares.py <samples.tsv> <G2PWModel folder> > reading-shares.tsv

samples.tsv is standalone.cpp's. Each sample is tagged in its context by g2pW (https://github.com/GitYCC/g2pW,
Apache-2.0; pip install g2pw onnxruntime-gpu; the model folder is downloaded on first use), a model that picks a
polyphonic character's reading from the sentence. Output, tab-separated: character, reading in data.txt's
spelling, samples read that way. Every reading g2pW chooses among has a row, also with no sample; a reading it
does not know has none. Characters g2pW has no choice of reading for are left out, and so are 一 and 不, whose
tone follows the next syllable.
"""
import collections
import sys

import onnxruntime
import torch.utils.data
from g2pw.api import G2PWConverter, predict
from g2pw.dataset import TextDataset

TONES = {"1": "", "2": "ˊ", "3": "ˇ", "4": "ˋ", "5": "˙"}
SANDHI = "一不"


def spell(reading):
    return reading[:-1] + TONES[reading[-1]]


def main(samples_path, model_dir):
    onnxruntime.preload_dlls()  # the CUDA libraries pip installed beside onnxruntime-gpu
    converter = G2PWConverter(model_dir=model_dir, use_cuda=True)
    texts, positions, characters = [], [], []
    with open(samples_path, encoding="utf-8") as f:
        for row in f:
            character, _, index, context = row.rstrip("\n").split("\t")
            if character in converter.char2phonemes and character not in SANDHI:
                if not (context[int(index)] == character):
                    raise AssertionError(row)
                texts.append(context)
                positions.append(int(index))
                characters.append(character)
    config = converter.config
    dataset = TextDataset(converter.tokenizer, converter.labels, converter.char2phonemes, converter.chars, texts, positions,
                          use_mask=config.use_mask, use_char_phoneme=config.use_char_phoneme,
                          window_size=config.window_size, for_train=False)
    loader = torch.utils.data.DataLoader(dataset, batch_size=512, collate_fn=dataset.create_mini_batch, num_workers=8)
    predictions, _ = predict(converter.session_g2pw, loader, converter.labels, turnoff_tqdm=False)
    counts = collections.defaultdict(collections.Counter)
    for character, prediction in zip(characters, predictions):
        reading = prediction.split(" ")[1] if config.use_char_phoneme else prediction
        counts[character][spell(reading)] += 1
    for character in sorted(counts):
        for reading in converter.char2phonemes[character]:
            counts[character][spell(reading)] += 0
        for reading, count in counts[character].most_common():
            print(character, reading, count, sep="\t")


if __name__ == "__main__":
    main(*sys.argv[1:])
