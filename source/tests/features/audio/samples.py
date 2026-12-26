"""Where the audio tests find sample media that is not part of this repository."""
import json
from pathlib import Path


def sample(folder, name):
    """The sample called name in a media folder (UB820_AUDIO_CORPUS, UB820_PCM_CORPUS, UB820_CIN_CORPUS): the file of that name,
    or the path that the folder's optional samples.json gives for it, relative to the folder."""
    index = Path(folder, 'samples.json')
    return Path(folder, json.loads(index.read_text(encoding='utf-8')).get(name, name) if index.is_file() else name)
