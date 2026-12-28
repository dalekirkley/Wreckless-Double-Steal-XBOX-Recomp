"""Contact sheet of every render pass from an RT_DUMP frame."""
import glob
from PIL import Image, ImageDraw
fs = sorted(glob.glob('private/run/pass_*.bmp')); C = 5
W = Image.new('RGB', (C * 256, -(-len(fs) // C) * 206), (60, 0, 60)); d = ImageDraw.Draw(W)
for k, f in enumerate(fs):
    i = Image.open(f).convert('RGB'); x = k % C * 256; y = k // C * 206
    W.paste(i.resize((254, 190)), (x, y + 14)); d.text((x, y), f[-16:-4] + ' max ' + str([e[1] for e in i.getextrema()]), fill=(255, 255, 0))
W.save('private/run/passes.png'); print(len(fs), W.size)
