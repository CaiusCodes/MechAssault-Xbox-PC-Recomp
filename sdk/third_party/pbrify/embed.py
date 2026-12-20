"""Writes sdk/runtime/gpu/ai_model.h: the PBRify SPAN 4x model (span4x.ncnn.param, span4x.ncnn.bin) as C++ arrays.
python sdk/third_party/pbrify/embed.py"""
import os

here = os.path.dirname(os.path.abspath(__file__))
param = open(os.path.join(here, 'span4x.ncnn.param'), 'rb').read().decode('ascii').replace('\r\n', '\n')
data = open(os.path.join(here, 'span4x.ncnn.bin'), 'rb').read()
out = os.path.join(here, '..', '..', 'runtime', 'gpu', 'ai_model.h')
with open(out, 'w', encoding='utf-8', newline='\n') as f:
    f.write('// breakdown-recomp patch: the PBRify SPAN 4x upscaler (sdk/third_party/pbrify, CC0) for ncnn, made by\n')
    f.write('// sdk/third_party/pbrify/embed.py\n#pragma once\n\n')
    f.write('inline const char kAiModelParam[] =\n    R"P(' + param + ')P";\n\n')
    f.write('alignas(16) inline const unsigned char kAiModelBin[%d] = {\n' % len(data))
    for i in range(0, len(data), 40):
        f.write(','.join(str(b) for b in data[i:i + 40]) + ',\n')
    f.write('};\n')
print(len(param), len(data))
