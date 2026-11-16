// SPDX-FileCopyrightText: 2026 Adafruit Industries
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

/** @brief Checked, allocation-free WOZ1/WOZ2 reader for 5.25-inch disks.
 * The caller owns the immutable image and output buffers. This does not decide
 * which physical head positions to write or reproduce analog copy protection.
 * FLUX and WRIT chunks are deliberately unsupported.
 */
class Adafruit_FloppyWOZ {
public:
  /** @brief Read exactly length bytes from a bounded, read-only file. */
  typedef bool (*Read)(void *context, uint32_t offset, uint8_t *data,
                       size_t length);
  bool begin(const uint8_t *image, size_t bytes);
  bool begin(Read reader, void *context, uint32_t bytes);
  bool hasTrack(uint8_t quarterTrack) const;
  uint8_t trackIndex(uint8_t quarterTrack) const;
  uint32_t bitCount(uint8_t quarterTrack) const;
  uint8_t bitTiming() const;
  size_t readTrack(uint8_t quarterTrack, uint8_t *output, size_t capacity);
  size_t flux(uint8_t quarterTrack, uint32_t revolutionMicroseconds,
              uint8_t *output, size_t capacity, uint8_t *trackBuffer = nullptr,
              size_t trackCapacity = 0, uint32_t startBit = 0);
  const char *error() const;

private:
  /** @brief Validated bitstream location, independent of container version. */
  struct Track {
    uint32_t offset; ///< File offset of packed channel bits.
    uint32_t bits;   ///< Exact cyclic bit count, including a partial last byte.
  };
  static const uint32_t WOZ1_TRACK_BYTES = 6656; ///< Fixed WOZ1 track stride.
  static const uint32_t WOZ1_DATA_BYTES = 6646;  ///< WOZ1 bitstream capacity.
  static const uint32_t WOZ2_TABLE_BYTES =
      1280;                        ///< 160 eight-byte descriptors.
  const uint8_t *_image = nullptr; ///< Borrowed, validated file bytes.
  Read _reader = nullptr;   ///< Optional file reader instead of memory image.
  void *_context = nullptr; ///< Borrowed reader context.
  uint32_t _bytes = 0;      ///< Source file size for bounded reads.
  bool _valid = false;      ///< Complete preflight succeeded.
  uint8_t _map[160] = {};   ///< Quarter-track to descriptor mapping.
  Track _tracks[160] = {};  ///< Normalized, validated track descriptors.
  uint8_t _bitTiming = 32;  ///< Channel bit duration in 125 ns units.
  const char *_error = "Not initialized"; ///< Last failure; empty on success.
  bool read(uint32_t offset, uint8_t *data, size_t bytes);
  bool validate();
};
