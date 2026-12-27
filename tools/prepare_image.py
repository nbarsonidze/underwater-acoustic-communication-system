#!/usr/bin/env python3
"""Convert a horizontal, MSB-first bitmap to a Nano PROGMEM header."""
import argparse,re,pathlib
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('input',type=pathlib.Path);p.add_argument('--array',help='Array identifier if the file has several arrays')
p.add_argument('--width',type=int,required=True);p.add_argument('--height',type=int,required=True)
p.add_argument('--output',type=pathlib.Path,default=pathlib.Path('ImageAsset.h'))
a=p.parse_args()
if not(1<=a.width<=128 and 1<=a.height<=64):p.error('Dimensions must fit 128x64')
if a.input.suffix.lower()=='.bin':data=a.input.read_bytes()
else:
 text=re.sub(r'/\*.*?\*/|//[^\n]*','',a.input.read_text(),flags=re.S)
 arrays=re.findall(r'\b(\w+)\s*\[[^\]]*\]\s*(?:PROGMEM\s*)?=\s*\{([^{}]*)\}',text)
 if a.array:arrays=[x for x in arrays if x[0]==a.array]
 if len(arrays)>1:p.error('Multiple arrays: select one with --array NAME')
 if a.array and not arrays:p.error('Named array not found')
 body=arrays[0][1] if arrays else text.strip().strip('{};')
 tokens=[t.strip() for t in body.split(',') if t.strip()]
 if not all(re.fullmatch(r'(?:0[xX][0-9a-fA-F]+|[0-9]+)',t) for t in tokens):p.error('Expected raw decimal/hex byte values or a C byte array')
 values=[int(t,16 if t.lower().startswith('0x') else 10) for t in tokens]
 if any(v>255 for v in values):p.error('Values must be 0..255')
 data=bytes(values)
expected=((a.width+7)//8)*a.height
if len(data)!=expected:p.error(f'Expected {expected} bytes; got {len(data)}. Select horizontal 1-bit mode.')
lines=[', '.join(f'0x{b:02x}' for b in data[i:i+16]) for i in range(0,len(data),16)]
a.output.write_text('#pragma once\n#include <Arduino.h>\n'+f'constexpr uint8_t imageWidth={a.width},imageHeight={a.height};\nconst uint8_t imageBitmap[] PROGMEM = {{\n'+',\n'.join(lines)+'\n};\nstatic_assert(sizeof(imageBitmap)==((imageWidth+7)/8)*imageHeight,"Wrong bitmap size");\n')
n=(len(data)+21)//22
print(f'Created {a.output}: {len(data)} bitmap bytes, {n} data packets + {(n+3)//4} optional parity packets.')
