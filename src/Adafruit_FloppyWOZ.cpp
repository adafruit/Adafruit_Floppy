// SPDX-FileCopyrightText: 2026 Adafruit Industries
// SPDX-License-Identifier: MIT
#include "Adafruit_FloppyWOZ.h"
#include "Adafruit_FloppyArchive.h"
#include "greasepack.h"
#include <string.h>

static uint32_t wozRead32(const uint8_t *p) {
  return p[0] + 256u * p[1] + 65536u * p[2] + 16777216u * p[3];
}

/** @brief Validate the entire container and every mapped track before writing.
 * @param image Complete WOZ file, retained unchanged until the reader is done.
 * @param bytes File length in bytes.
 * @return True for a supported, structurally valid file with a valid CRC (when
 * supplied). Does not validate the filesystem, sectors or copy protection.
 */
bool Adafruit_FloppyWOZ::begin(const uint8_t *image, size_t bytes) {
  _image = image;
  _reader = nullptr;
  _bytes = bytes <= UINT32_MAX ? bytes : 0;
  return validate();
}

/** @brief Validate a file using bounded reads and no whole-image allocation.
 * @param reader Exact-read callback; the caller handles filesystem ownership.
 * @param context Borrowed callback context, retained for subsequent flux calls.
 * @param bytes Source file size.
 * @return True on complete structural/CRC validation. Keep the source
 * unchanged.
 */
bool Adafruit_FloppyWOZ::begin(Read reader, void *context, uint32_t bytes) {
  _image = nullptr;
  _reader = reader;
  _context = context;
  _bytes = bytes;
  return validate();
}

/** @brief Read a bounded range from the selected source.
 * @param offset File offset. @param data Destination. @param bytes Byte count.
 * @return True on complete read.
 */
bool Adafruit_FloppyWOZ::read(uint32_t offset, uint8_t *data, size_t bytes) {
  if (offset > _bytes || bytes > _bytes - offset)
    return false;
  if (_image) {
    memcpy(data, _image + offset, bytes);
    return true;
  }
  return _reader && _reader(_context, offset, data, bytes);
}

/** @brief Check chunks, CRC and mapped descriptors. @return True on success. */
bool Adafruit_FloppyWOZ::validate() {
  _valid = false;
  memset(_tracks, 0, sizeof(_tracks));
  uint8_t buffer[512], info[60] = {};
  _error = "Invalid WOZ header";
  if (!read(0, buffer, 12) || memcmp(buffer, "WOZ", 3) ||
      (buffer[3] != '1' && buffer[3] != '2') ||
      memcmp(buffer + 4, "\xff\x0a\x0d\x0a", 4))
    return false;
  bool legacy = buffer[3] == '1';
  uint32_t crc = wozRead32(buffer + 8), calculated = 0;
  for (uint32_t offset = 12; offset < _bytes;) {
    size_t length = _bytes - offset;
    if (length > sizeof(buffer))
      length = sizeof(buffer);
    _error = "WOZ source read failed";
    if (!read(offset, buffer, length))
      return false;
    calculated = Adafruit_FloppyArchive::crc32(buffer, length, calculated);
    offset += length;
  }
  if (crc && crc != calculated) {
    _error = "WOZ CRC mismatch";
    return false;
  }
  bool haveInfo = false, haveMap = false, haveTracks = false;
  uint32_t trackBytes = 0, trackStart = 0;
  for (uint32_t offset = 12; offset < _bytes;) {
    _error = "Truncated WOZ chunk";
    if (!read(offset, buffer, 8))
      return false;
    const uint8_t *chunk = buffer;
    size_t size = wozRead32(chunk + 4);
    offset += 8;
    if (size > _bytes - offset)
      return false;
    _error = "Invalid or duplicate WOZ chunk";
    if (!memcmp(chunk, "INFO", 4)) {
      if (haveInfo || size != 60 || !read(offset, info, 60))
        return false;
      haveInfo = true;
    } else if (!memcmp(chunk, "TMAP", 4)) {
      if (haveMap || size != 160 || !read(offset, _map, 160))
        return false;
      haveMap = true;
    } else if (!memcmp(chunk, "TRKS", 4)) {
      if (haveTracks ||
          (legacy &&
           (size % WOZ1_TRACK_BYTES || size > 160 * WOZ1_TRACK_BYTES)) ||
          (!legacy && size < WOZ2_TABLE_BYTES))
        return false;
      haveTracks = true;
      trackStart = offset;
      trackBytes = size;
    } else if (!memcmp(chunk, "FLUX", 4) || !memcmp(chunk, "WRIT", 4)) {
      _error = "WOZ FLUX/WRIT not supported";
      return false;
    }
    offset += size;
  }
  _error = "Need single-sided 5.25-inch WOZ bitstreams";
  if (!haveInfo || !haveMap || !haveTracks || info[1] != 1 ||
      (legacy && info[0] != 1) ||
      (!legacy &&
       (info[0] < 2 || info[0] > 3 || info[37] != 1 ||
        (info[0] >= 3 && (info[46] || info[47] || info[48] || info[49])))))
    return false;
  _bitTiming = legacy ? 32 : info[39];
  for (size_t q = 0; q < 160; q++) {
    if (_map[q] == 255)
      continue;
    _error = "Invalid WOZ track map";
    if (_map[q] >= 160)
      return false;
    Track &track = _tracks[_map[q]];
    if (track.bits)
      continue; // Several neighboring head positions can share one stream.
    _error = "Invalid WOZ track bounds";
    if (legacy) {
      // WOZ1 has a fixed bitstream followed by a ten-byte footer. Its byte
      // count excludes that footer; the exact bit count can end mid-byte.
      uint32_t relative = _map[q] * WOZ1_TRACK_BYTES;
      if (relative >= trackBytes ||
          !read(trackStart + relative + WOZ1_DATA_BYTES, buffer, 10))
        return false;
      uint32_t bytes = buffer[0] + 256u * buffer[1];
      uint32_t bits = buffer[2] + 256u * buffer[3];
      if (!bits || bytes > WOZ1_DATA_BYTES || (bits + 7) / 8 > bytes)
        return false;
      track.offset = trackStart + relative;
      track.bits = bits;
    } else {
      if (!read(trackStart + 8 * _map[q], buffer, 8))
        return false;
      uint32_t start = (buffer[0] + 256u * buffer[1]) * 512u;
      uint32_t length = (buffer[2] + 256u * buffer[3]) * 512u;
      uint32_t bits = wozRead32(buffer + 4);
      if (!length || !bits || start < trackStart + WOZ2_TABLE_BYTES ||
          start > trackStart + trackBytes ||
          length > trackStart + trackBytes - start ||
          bits > (uint64_t)length * 8)
        return false;
      track.offset = start;
      track.bits = bits;
    }
  }
  _valid = true;
  _error = "";
  return true;
}

/** @brief Test whether a quarter-track has a mapped bitstream.
 * @param quarterTrack Physical position 0..159, in quarter-track steps.
 * @return True if begin succeeded and the requested position is mapped.
 */
bool Adafruit_FloppyWOZ::hasTrack(uint8_t quarterTrack) const {
  return _valid && quarterTrack < 160 && _map[quarterTrack] != 255;
}

/** @brief Identify shared streams without depending on WOZ chunk layout.
 * @param quarterTrack Physical position 0..159.
 * @return TRKS index, or 255 for an empty/invalid position.
 */
uint8_t Adafruit_FloppyWOZ::trackIndex(uint8_t quarterTrack) const {
  return hasTrack(quarterTrack) ? _map[quarterTrack] : 255;
}

/** @brief Return the exact length of a mapped cyclic track.
 * @param quarterTrack Physical position 0..159.
 * @return Channel-bit count, or zero for an unmapped/invalid track.
 */
uint32_t Adafruit_FloppyWOZ::bitCount(uint8_t quarterTrack) const {
  if (!hasTrack(quarterTrack))
    return 0;
  return _tracks[_map[quarterTrack]].bits;
}

/** @brief Get the image's channel-bit duration in 125 ns units.
 * @return INFO optimal timing for WOZ2, 32 (4 us) for WOZ1, or zero if invalid.
 */
uint8_t Adafruit_FloppyWOZ::bitTiming() const {
  return _valid ? _bitTiming : 0;
}

/** @brief Copy unmodified, MSB-first packed channel bits for playback.
 * @param quarterTrack Physical position 0..159.
 * @param output Caller-owned destination; bits beyond bitCount are padding.
 * @param capacity Destination size in bytes.
 * @return Bytes copied, or zero on a missing track, short buffer or read error.
 */
size_t Adafruit_FloppyWOZ::readTrack(uint8_t quarterTrack, uint8_t *output,
                                     size_t capacity) {
  _error = "WOZ track read / buffer capacity";
  if (!hasTrack(quarterTrack) || !output)
    return 0;
  const Track &track = _tracks[_map[quarterTrack]];
  size_t bytes = (track.bits + 7) / 8;
  if (capacity < bytes || !read(track.offset, output, bytes))
    return 0;
  _error = "";
  return bytes;
}

/** @brief Convert two cyclic revolutions to packed 24 MHz transition intervals.
 * Scale the complete bitstream to the measured rotation period. The second
 * revolution keeps the writer fed until hardware INDEX stops it. Long zero
 * runs remain transition-free; no random weak bits or sector repairs are added.
 * @param quarterTrack Physical position 0..159.
 * @param revolutionMicroseconds Measured rotation period, 180000..220000 us.
 * @param output Caller-owned buffer; use SRAM when feeding a hardware writer.
 * @param capacity Output buffer capacity in bytes.
 * @param trackBuffer SRAM scratch space for callback-based reads; ignored for
 * an in-memory image. @param trackCapacity Scratch capacity, 8192 is
 * sufficient.
 * @param startBit First channel bit in the cyclic output. When writing with
 * INDEX, delay both write boundaries by startBit / bitCount revolutions to
 * preserve the track's original angular alignment.
 * @return Packed byte count, or zero on unsupported timing/capacity. On failure
 * discard the partial output. Intervals fit the RP2 writer's 16-bit delay.
 */
size_t Adafruit_FloppyWOZ::flux(uint8_t quarterTrack,
                                uint32_t revolutionMicroseconds,
                                uint8_t *output, size_t capacity,
                                uint8_t *trackBuffer, size_t trackCapacity,
                                uint32_t startBit) {
  _error = "Missing WOZ track / invalid rotation period";
  if (!hasTrack(quarterTrack) || !output || !capacity ||
      revolutionMicroseconds < 180000 || revolutionMicroseconds > 220000)
    return 0;
  const Track &track = _tracks[_map[quarterTrack]];
  uint32_t offset = track.offset;
  uint32_t bits = track.bits;
  _error = "Unsupported WOZ bit timing";
  if (bits < 32000 || bits > 65536 || startBit >= bits)
    return 0;
  const uint8_t *data = _image ? _image + offset : trackBuffer;
  if (!_image) {
    _error = "WOZ track read / scratch capacity";
    if (!trackBuffer || trackCapacity < (bits + 7) / 8 ||
        !read(offset, trackBuffer, (bits + 7) / 8))
      return 0;
  }
  uint8_t *next = output, *end = output + capacity;
  uint32_t previous = 0;
  uint32_t period = revolutionMicroseconds * 24;
  for (uint32_t i = 0; i < bits * 2; i++) {
    uint32_t bit = (i + startBit) % bits;
    // WOZ channel bits are MSB-first; a one is a physical transition.
    if (!(data[bit / 8] & (0x80 >> (bit % 8))))
      continue;
    uint32_t tick = ((uint64_t)(i + 1) * period + bits / 2) / bits;
    uint32_t delta = tick - previous;
    _error = "WOZ transition interval out of range";
    if (delta <= 20 || delta > 65535)
      return 0;
    next = greasepack(next, end, delta);
    _error = "WOZ flux buffer too small";
    if (next == end)
      return 0;
    previous = tick;
  }
  _error = "WOZ track has no transitions";
  if (next == output)
    return 0;
  _error = "";
  return next - output;
}

/** @brief Describe the most recent parse/conversion failure.
 * @return Borrowed message, or an empty string after success.
 */
const char *Adafruit_FloppyWOZ::error() const { return _error; }
