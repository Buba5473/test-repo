// Flake++ — cli/cli_common.hpp
// Shared include block for every CLI translation unit.
// this block was copy-pasted into 11 files.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include "flakepp/region_decoder.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/encode/lossy_config.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/simd.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/stereo.hpp"
#include <iterator>
#if defined(_WIN32)
#  include <io.h>
#else
#  include <unistd.h>
#endif
#include "flakepp/metadata.hpp"
#include "flakepp/split.hpp"
#include "flakepp/config.hpp"
#include "flakepp/glob.hpp"
#include "flakepp/signal.hpp"
#include "flakepp/i18n.hpp"
#include "flakepp/presets.hpp"
#include "flakepp/replaygain.hpp"
#include "self_test.hpp"
#include "flakepp/wav_writer.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/cue.hpp"
#include "flakepp/lossy/hybrid.hpp"
#include "flakepp/io.hpp"
#include "flakepp/aiff.hpp"
#include "flakepp/caf.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/ape.hpp"
#include "flakepp/intermediate/tak.hpp"
#include "flakepp/metadata/wave_metadata.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "options.hpp"
#include "output.hpp"
#include "batch.hpp"
#include "commands.hpp"
