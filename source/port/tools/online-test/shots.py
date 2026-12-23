# shots.py RUNDIR [A B ...]: turns the copies' raw frame dumps (RUNDIR/<copy>/shots/*.raw, 1920x1080 BGRA) into
# RUNDIR/A.png, B.png ... (960x540, newest dump of each copy; default copies A and B) and deletes the raws.
# run.sh calls it only when a step failed.
import glob, os, sys
from PIL import Image
run = sys.argv[1]
for c in sys.argv[2:] or ('A', 'B'):
    raws = sorted(glob.glob(f'{run}/{c}/shots/*.raw'), key=os.path.getmtime)
    for f in raws:
        try:
            if f == raws[-1]:
                Image.frombytes('RGBA', (1920, 1080), open(f, 'rb').read(), 'raw', 'BGRA').convert('RGB').resize((960, 540)).save(f'{run}/{c}.png')
                print(f'{run}/{c}.png')
        except Exception as e:
            print(f, e)
        os.remove(f)
