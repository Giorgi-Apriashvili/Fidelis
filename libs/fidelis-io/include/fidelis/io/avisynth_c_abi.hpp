#pragma once

#include <cstdint>

namespace fidelis::io::avs_abi {

struct AVS_ScriptEnvironment;
struct AVS_Clip;
struct AVS_VideoFrame;
struct AVS_Map;

struct AVS_Value {
  short type = 'v';
  short array_size = 0;
  union {
    void* clip;
    char boolean;
    int integer;
    int64_t long_int;
    float floating_pt;
    double double_pt;
    const char* string;
    const AVS_Value* array;
  } d{};
};
static_assert(sizeof(AVS_Value) == 16, "AVS_Value must match 64-bit AviSynth+ C ABI");

struct AVS_VideoInfo {
  int width;
  int height;
  unsigned fps_numerator;
  unsigned fps_denominator;
  int num_frames;
  int pixel_type;
  int audio_samples_per_second;
  int sample_type;
  int64_t num_audio_samples;
  int nchannels;
  int image_type;
};

constexpr int AVS_INTERFACE_V6 = 6;
constexpr int AVS_PLANAR_Y = 1 << 0;
constexpr int AVS_PLANAR_U = 1 << 1;
constexpr int AVS_PLANAR_V = 1 << 2;
constexpr int AVS_PLANAR_A = 1 << 3;
constexpr int AVS_PLANAR_R = 1 << 5;
constexpr int AVS_PLANAR_G = 1 << 6;
constexpr int AVS_PLANAR_B = 1 << 7;

inline AVS_Value make_string(const char* s) noexcept {
  AVS_Value v;
  v.type = 's';
  v.d.string = s;
  return v;
}
inline AVS_Value make_int(int n) noexcept {
  AVS_Value v;
  v.type = 'i';
  v.d.integer = n;
  return v;
}
inline AVS_Value make_bool(bool b) noexcept {
  AVS_Value v;
  v.type = 'b';
  v.d.boolean = b ? 1 : 0;
  return v;
}
inline AVS_Value make_array(const AVS_Value* arr, int count) noexcept {
  AVS_Value v;
  v.type = 'a';
  v.array_size = static_cast<short>(count);
  v.d.array = arr;
  return v;
}
inline bool is_error(const AVS_Value& v) noexcept { return v.type == 'e'; }
inline bool is_clip(const AVS_Value& v) noexcept { return v.type == 'c'; }

struct AvsLibrary {
  void* module = nullptr;
  AVS_ScriptEnvironment* (*create_script_environment)(int) = nullptr;
  void (*delete_script_environment)(AVS_ScriptEnvironment*) = nullptr;
  int (*function_exists)(AVS_ScriptEnvironment*, const char*) = nullptr;
  int (*set_working_dir)(AVS_ScriptEnvironment*, const char*) = nullptr;
  AVS_Value (*invoke)(AVS_ScriptEnvironment*, const char*, AVS_Value, const char**) = nullptr;
  AVS_Clip* (*take_clip)(AVS_Value, AVS_ScriptEnvironment*) = nullptr;
  void (*set_to_clip)(AVS_Value*, AVS_Clip*) = nullptr;
  void (*release_clip)(AVS_Clip*) = nullptr;
  void (*release_value)(AVS_Value) = nullptr;
  const char* (*clip_get_error)(AVS_Clip*) = nullptr;
  const AVS_VideoInfo* (*get_video_info)(AVS_Clip*) = nullptr;
  AVS_VideoFrame* (*get_frame)(AVS_Clip*, int) = nullptr;
  void (*release_video_frame)(AVS_VideoFrame*) = nullptr;
  const uint8_t* (*get_read_ptr_p)(const AVS_VideoFrame*, int) = nullptr;
  int (*get_pitch_p)(const AVS_VideoFrame*, int) = nullptr;
  int (*get_row_size_p)(const AVS_VideoFrame*, int) = nullptr;
  int (*get_height_p)(const AVS_VideoFrame*, int) = nullptr;
  int (*is_420)(const AVS_VideoInfo*) = nullptr;
  int (*is_422)(const AVS_VideoInfo*) = nullptr;
  int (*is_444)(const AVS_VideoInfo*) = nullptr;
  int (*is_y)(const AVS_VideoInfo*) = nullptr;
  int (*is_planar_rgb)(const AVS_VideoInfo*) = nullptr;
  int (*is_planar_rgba)(const AVS_VideoInfo*) = nullptr;
  int (*bits_per_component)(const AVS_VideoInfo*) = nullptr;
  int (*component_size)(const AVS_VideoInfo*) = nullptr;
  const AVS_Map* (*get_frame_props_ro)(AVS_ScriptEnvironment*, const AVS_VideoFrame*) = nullptr;
  int64_t (*prop_get_int)(AVS_ScriptEnvironment*, const AVS_Map*, const char*, int, int*) = nullptr;

  [[nodiscard]] bool loaded() const noexcept { return module != nullptr; }
};

const AvsLibrary& load_avisynth();

}  // namespace fidelis::io::avs_abi
