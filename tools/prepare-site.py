#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Package the static installer; publish a firmware only after a successful build."""
import argparse
import hashlib
import json
import shutil
import zipfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--firmware', type=Path)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
if args.output.resolve() == (root/'site').resolve():
    parser.error('Output must differ from site source')
shutil.copytree(root/'site', args.output, dirs_exist_ok=True)
shutil.copyfile(root/'LICENSE',args.output/'LICENSE')
downloads=args.output/'downloads'
downloads.mkdir(exist_ok=True)
with zipfile.ZipFile(downloads/'NOCT-DAW-scripts.zip','w',zipfile.ZIP_DEFLATED) as archive:
    for file in sorted((root/'integrations').rglob('*.py')):
        if '__pycache__' not in file.parts:
            archive.write(file,file.relative_to(root/'integrations'))
    archive.write(root/'README.md','README.md')
    archive.write(root/'README.ru.md','README.ru.md')
if args.firmware:
    data = args.firmware.read_bytes()
    if len(data) < 960 or len(data) > 2*1024*1024:
        raise SystemExit('Invalid package size')
    product = ''.join(chr((data[i*48+47]-i-1)&255) for i in range(20) if data[i*48+47]!=125)
    if not product.startswith('FM-1_90625'):
        raise SystemExit('Not a NOCT package')
    directory=args.output/'firmware'
    directory.mkdir(exist_ok=True)
    digest=hashlib.sha256(data).hexdigest()
    filename=f'noct-usb-{digest}.fwsc'
    (directory/filename).write_bytes(data)
    version={'FM-1_90625000907':'NOCT AFTERGLOW 0.9.7 / USB + BLUETOOTH','FM-1_90625000906':'NOCT AFTERGLOW 0.9.6 / USB + BLUETOOTH','FM-1_90625000905':'NOCT AFTERGLOW 0.9.5 / USB + BLUETOOTH','FM-1_90625000600':'NOCT AFTERGLOW 0.6.0 / USB','FM-1_90625000500':'NOCT MIDI 0.5.0 / USB','FM-1_90625000400':'NOCT MIDI 0.4.0 / USB','FM-1_90625000300':'NOCT MIDI 0.3.0 / USB','FM-1_90625000700':'NOCT AFTERGLOW 0.7.0 / USB','FM-1_90625000701':'NOCT AFTERGLOW 0.7.1 / USB','FM-1_90625000702':'NOCT AFTERGLOW 0.7.2 / USB','FM-1_90625000800':'NOCT AFTERGLOW 0.8.0 / USB','FM-1_90625000801':'NOCT AFTERGLOW 0.8.1 / USB','FM-1_90625000802':'NOCT AFTERGLOW 0.8.2 / USB','FM-1_90625000900':'NOCT AFTERGLOW 0.9.0 / USB','FM-1_90625000901':'NOCT AFTERGLOW 0.9.1 / USB','FM-1_90625000902':'NOCT AFTERGLOW 0.9.2 / USB','FM-1_90625000903':'NOCT AFTERGLOW 0.9.3 / USB + BLUETOOTH','FM-1_90625000904':'NOCT AFTERGLOW 0.9.4 / USB + BLUETOOTH','FM-1_90625000200':'NOCT MIDI 0.2.0 / USB'}.get(product,'NOCT FM / USB alpha')
    manifest={'schema':1,'builds':[{'version':version,'product':product,
        'sha256':digest,'bytes':len(data),'url':f'./firmware/{filename}'}]}
    (args.output/'firmware.json').write_text(json.dumps(manifest,indent=2)+'\n')
print(f'Installer ready: {args.output} / firmware: {bool(args.firmware)}')
