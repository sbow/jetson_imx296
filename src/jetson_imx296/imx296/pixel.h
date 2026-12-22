// SPDX-License-Identifier: MIT
/// @file pixel.h
/// @brief Layout of IMX296 pixels in the buffers NVIDIA's VI writes, and
/// optional CPU conversions.
///
/// VI stores each RAW10 pixel in a 16-bit little-endian word, MSB-aligned,
/// with the low 6 bits repeating the value's top 6 bits:
///
///     word = (v << 6) | (v >> 4)        v = word >> 6   (0..1023)
///
/// (verified on every pixel of frames from both cameras; docs/learnings.md
/// "Bring-up on hardware"). Because of the bit replication the word is
/// also a correctly scaled 16-bit image: 0 -> 0 and 1023 -> 65535.
/// Consumers that only need
/// brightness can use the word as is, or as word / 65535.0f.
///
/// Frames are handed out raw. Conversion is optional and belongs in the first
/// consumer: on the CPU, the helpers below (one pass, memory-bound, about the
/// cost of a memcpy); on the GPU, a shift inside the first kernel (see
/// cuda/frame_stats.h). Rows are `stride_bytes` apart, which is larger than
/// width * 2 (see Imx296Camera: the stride is padded to 64 bytes).
///
/// CUDA-free (see README "Design invariants").

#ifndef JETSON_IMX296_IMX296_PIXEL_H_
#define JETSON_IMX296_IMX296_PIXEL_H_

#include <cstddef>
#include <cstdint>

namespace jetson_imx296::imx296 {

inline constexpr int kRawBits = 10;
inline constexpr int kWordShift = 16 - kRawBits;  ///< 6
inline constexpr uint16_t kRawMax = (1u << kRawBits) - 1;  ///< 1023

/// Sensor value (0..1023) of one buffer word.
inline constexpr uint16_t Raw10(uint16_t word) { return word >> kWordShift; }

/// The buffer word VI writes for sensor value @p v (0..1023).
inline constexpr uint16_t WordFromRaw10(uint16_t v) {
  return static_cast<uint16_t>((v << kWordShift) | (v >> (kRawBits - kWordShift)));
}

/// Copies a frame to @p dst as plain 10-bit values (0..1023), one uint16_t per
/// pixel, @p dst_stride_px pixels per row (>= width; pass width to compact).
void UnpackRaw10(const void* src, int width, int height, size_t src_stride_bytes,
                 uint16_t* dst, size_t dst_stride_px);

/// Copies a frame to @p dst as 8-bit values (word >> 8, i.e. the top 8 of
/// the 10 bits), @p dst_stride bytes per row. For previews and PGM files.
void ToGray8(const void* src, int width, int height, size_t src_stride_bytes,
             uint8_t* dst, size_t dst_stride);

/// Number of pixels whose word does not follow the layout above (low bits
/// not a copy of the top bits). 0 for a correct frame; a cheap integrity
/// check for tests and for detecting a changed VI format.
size_t CountLayoutViolations(const void* src, int width, int height,
                             size_t src_stride_bytes);

/// Writes a binary PGM of @p width x @p height pixels, rows @p stride_bytes
/// apart in @p data. @p maxval (1..65535) goes into the header and selects
/// the input type: below 256, @p data is uint8_t samples; otherwise it is
/// uint16_t samples in host byte order, written big-endian as PGM requires.
/// Samples are written as they are and must not exceed @p maxval: pass VI
/// words with 65535 (they are scaled 16-bit values), or UnpackRaw10()
/// output with 1023. Returns false if the file cannot be opened or written.
bool WritePgm(const char* path, const void* data, int width, int height,
              size_t stride_bytes, int maxval);

}  // namespace jetson_imx296::imx296

#endif  // JETSON_IMX296_IMX296_PIXEL_H_
