#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# upscale.comp, upscale_fft.comp and upscale_matrix.comp -> *_spv.inc (committed, so that a build needs no shader compiler)
cd "$(dirname "$0")" && glslangValidator -V --target-env vulkan1.2 -x -o upscale_spv.inc upscale.comp &&
    glslangValidator -V --target-env vulkan1.2 -x -o upscale_fft_spv.inc upscale_fft.comp &&
    glslangValidator -V --target-env vulkan1.3 -x -o upscale_matrix_spv.inc upscale_matrix.comp
