#!/bin/bash
# shot.sh NAME: saves the current frame as dump/NAME.png (the presented image is BGRA on Windows)
D=/c/eoh-pc/work/drive/dump; before=$(ls $D/output_*.raw 2>/dev/null | wc -l)
touch /c/eoh-pc/work/drive/trigger
for i in $(seq 1 40); do n=$(ls $D/output_*.raw 2>/dev/null | wc -l); [ $n -gt $before ] && break; timeout 0.25 tail -f /dev/null; done
timeout 0.5 tail -f /dev/null
f=$(ls -t $D/output_*.raw | head -1)
python -c "
from PIL import Image;import sys
im=Image.frombytes('RGBA',(1920,1080),open(sys.argv[1],'rb').read(),'raw','BGRA');im.convert('RGB').resize((960,540)).save(sys.argv[2])" "$f" "$D/$1.png" && echo "$D/$1.png"
