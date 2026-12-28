"""Contact sheet of the screenshots from the last run."""
import glob, sys
from PIL import Image
fs = sorted(glob.glob('private/run/shot_*.bmp')); n = int(sys.argv[1]) if len(sys.argv) > 1 else 12
fs = fs[::max(1, -(-len(fs) // n))]; W = Image.new('RGB', (4 * 320, max(1, (len(fs) + 3) // 4) * 240))
for k, f in enumerate(fs): W.paste(Image.open(f).convert('RGB').resize((320, 240)), (k % 4 * 320, k // 4 * 240))
W.save('private/run/sheet.png'); print([f[-9:-4] for f in fs])
