PBRify_UpscalerSPANV4 (4x-PBRify_UpscalerSPANV4.pth) by Kim2091, part of PBRify_Remix
(https://github.com/Kim2091/PBRify_Remix, Extras/Old_Models), CC0 1.0 (public domain dedication, LICENSE.txt), listed at
https://openmodeldb.info/models/4x-PBRify-UpscalerSPANV4. A SPAN network trained to upscale old game textures 4x.

span4x.ncnn.param / span4x.ncnn.bin: the same weights for ncnn, converted with pnnx 2026-12-09 (input in0, RGB 0..1;
output out0, 4x). Checked against the PyTorch model: largest difference 0.0012 on a 0..1 scale. sdk/runtime/gpu/
ai_model.h embeds both (made by embed.py), so a release carries the model in the executable.
