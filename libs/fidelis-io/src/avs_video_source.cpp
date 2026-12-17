#include "fidelis/io/avisynth_c_abi.hpp"
#include "fidelis/io/runtime_paths.hpp"
#include "fidelis/io/video_source.hpp"

#include <cstring>
#include <format>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fidelis::io {

namespace avs_abi {

const AvsLibrary& load_avisynth() {
  static AvsLibrary lib = []() {
    AvsLibrary out;
#ifdef _WIN32
    HMODULE mod = static_cast<HMODULE>(load_avisynth_dll());
    if (!mod) return out;
    auto bind = [mod]<typename Fn>(Fn& fn, const char* name) -> bool {
      fn = reinterpret_cast<Fn>(GetProcAddress(mod, name));
      return fn != nullptr;
    };
    bool ok = true;
    ok &= bind(out.create_script_environment, "avs_create_script_environment");
    ok &= bind(out.delete_script_environment, "avs_delete_script_environment");
    ok &= bind(out.function_exists, "avs_function_exists");
    ok &= bind(out.set_working_dir, "avs_set_working_dir");
    ok &= bind(out.invoke, "avs_invoke");
    ok &= bind(out.take_clip, "avs_take_clip");
    ok &= bind(out.set_to_clip, "avs_set_to_clip");
    ok &= bind(out.release_clip, "avs_release_clip");
    ok &= bind(out.release_value, "avs_release_value");
    ok &= bind(out.clip_get_error, "avs_clip_get_error");
    ok &= bind(out.get_video_info, "avs_get_video_info");
    ok &= bind(out.get_frame, "avs_get_frame");
    ok &= bind(out.release_video_frame, "avs_release_video_frame");
    ok &= bind(out.get_read_ptr_p, "avs_get_read_ptr_p");
    ok &= bind(out.get_pitch_p, "avs_get_pitch_p");
    ok &= bind(out.get_row_size_p, "avs_get_row_size_p");
    ok &= bind(out.get_height_p, "avs_get_height_p");
    ok &= bind(out.is_420, "avs_is_420");
    ok &= bind(out.is_422, "avs_is_422");
    ok &= bind(out.is_444, "avs_is_444");
    ok &= bind(out.is_y, "avs_is_y");
    ok &= bind(out.is_planar_rgb, "avs_is_planar_rgb");
    ok &= bind(out.is_planar_rgba, "avs_is_planar_rgba");
    ok &= bind(out.bits_per_component, "avs_bits_per_component");
    ok &= bind(out.component_size, "avs_component_size");
    bind(out.get_frame_props_ro, "avs_get_frame_props_ro");
    bind(out.prop_get_int, "avs_prop_get_int");
    if (ok) {
      out.module = mod;
    } else {
      FreeLibrary(mod);
    }
#endif
    return out;
  }();
  return lib;
}

}  // namespace avs_abi

bool is_avisynth_available() noexcept { return avs_abi::load_avisynth().loaded(); }

namespace {

using namespace avs_abi;

void map_itu_props(const AvsLibrary& lib, AVS_ScriptEnvironment* env, const AVS_VideoFrame* frame,
                   core::VideoMetadata& meta) {
  if (!lib.get_frame_props_ro || !lib.prop_get_int) return;
  const AVS_Map* props = lib.get_frame_props_ro(env, frame);
  if (!props) return;
  auto get_i = [&](const char* key, int64_t& val) -> bool {
    int err = 0;
    val = lib.prop_get_int(env, props, key, 0, &err);
    return err == 0;
  };
  int64_t v = 0;
  if (get_i("_Matrix", v)) {
    if (v == 0) meta.matrix = core::ColorMatrix::IdentityRGB;
    else if (v == 1) meta.matrix = core::ColorMatrix::BT709;
    else if (v == 5 || v == 6) meta.matrix = core::ColorMatrix::BT601;
    else if (v == 9) meta.matrix = core::ColorMatrix::BT2020_NCL;
  }
  if (get_i("_Transfer", v)) {
    if (v == 1 || v == 6) meta.transfer = core::ColorTransfer::BT709;
    else if (v == 8) meta.transfer = core::ColorTransfer::Linear;
    else if (v == 13) meta.transfer = core::ColorTransfer::SRGB;
    else if (v == 16) meta.transfer = core::ColorTransfer::PQ_HDR10;
    else if (v == 18) meta.transfer = core::ColorTransfer::HLG;
  }
  if (get_i("_Primaries", v)) {
    if (v == 1) meta.primaries = core::ColorPrimaries::BT709;
    else if (v == 5 || v == 6) meta.primaries = core::ColorPrimaries::BT601;
    else if (v == 9) meta.primaries = core::ColorPrimaries::BT2020;
  }
  if (get_i("_ColorRange", v)) {
    meta.range = (v == 0) ? core::ColorRange::Full : core::ColorRange::Limited;
  }
}

class AvsVideoSource final : public IVideoSource {
 public:
  AvsVideoSource(AVS_ScriptEnvironment* env, AVS_Clip* clip, core::VideoMetadata meta,
                 std::string desc)
      : env_(env), clip_(clip), meta_(meta), desc_(std::move(desc)) {}

  ~AvsVideoSource() override {
    const auto& lib = load_avisynth();
    if (clip_) lib.release_clip(clip_);
    if (env_) lib.delete_script_environment(env_);
  }

  const core::VideoMetadata& metadata() const noexcept override { return meta_; }
  bool is_random_access() const noexcept override { return true; }
  std::string backend_description() const override { return desc_; }

  std::expected<void, std::string> read_frame(int frame_index, core::PlanarFrame& out) override {
    std::scoped_lock lock(mtx_);
    if (frame_index < 0 || frame_index >= meta_.num_frames) {
      return std::unexpected(std::format("Frame {} out of range [0, {})", frame_index, meta_.num_frames));
    }
    const auto& lib = load_avisynth();
    AVS_VideoFrame* f = lib.get_frame(clip_, frame_index);
    if (!f) {
      const char* err = lib.clip_get_error(clip_);
      return std::unexpected(err ? std::string(err) : "avs_get_frame returned null");
    }

    out.allocate(meta_.width, meta_.height, meta_.format, meta_.sample_type, meta_.bit_depth);
    const int planes_rgb[3] = {AVS_PLANAR_R, AVS_PLANAR_G, AVS_PLANAR_B};
    const int planes_yuv[3] = {AVS_PLANAR_Y, AVS_PLANAR_U, AVS_PLANAR_V};
    const int* plane_ids = (meta_.format == core::PixelFormat::PlanarRGB) ? planes_rgb : planes_yuv;

    for (int p = 0; p < meta_.num_planes(); ++p) {
      const uint8_t* src = lib.get_read_ptr_p(f, plane_ids[p]);
      const int pitch = lib.get_pitch_p(f, plane_ids[p]);
      const int row_bytes = lib.get_row_size_p(f, plane_ids[p]);
      const int ph = lib.get_height_p(f, plane_ids[p]);
      uint8_t* dst = out.data(p);
      const size_t dst_stride = out.stride(p);
      for (int y = 0; y < ph; ++y) {
        std::memcpy(dst + static_cast<size_t>(y) * dst_stride,
                    src + static_cast<size_t>(y) * pitch, static_cast<size_t>(row_bytes));
      }
    }
    lib.release_video_frame(f);
    return {};
  }

 private:
  std::mutex mtx_;
  AVS_ScriptEnvironment* env_ = nullptr;
  AVS_Clip* clip_ = nullptr;
  core::VideoMetadata meta_;
  std::string desc_;
};

std::expected<std::unique_ptr<IVideoSource>, std::string> finalize_clip(
    AVS_ScriptEnvironment* env, AVS_Value clip_val, std::string desc) {
  const auto& lib = load_avisynth();
  if (is_error(clip_val)) {
    std::string msg = clip_val.d.string ? clip_val.d.string : "AviSynth error";
    lib.release_value(clip_val);
    lib.delete_script_environment(env);
    return std::unexpected(msg);
  }
  if (!is_clip(clip_val)) {
    lib.release_value(clip_val);
    lib.delete_script_environment(env);
    return std::unexpected("AviSynth script did not return a video clip");
  }

  AVS_Clip* clip = lib.take_clip(clip_val, env);
  lib.release_value(clip_val);
  const AVS_VideoInfo* vi = lib.get_video_info(clip);
  if (!vi || vi->width <= 0 || vi->height <= 0 || vi->num_frames <= 0) {
    lib.release_clip(clip);
    lib.delete_script_environment(env);
    return std::unexpected("AviSynth clip has no video stream");
  }

  // Convert interleaved RGB/YUY2 to planar losslessly inside AviSynth+
  auto is_supported_planar = [&](const AVS_VideoInfo* v) {
    return lib.is_420(v) || lib.is_422(v) || lib.is_444(v) || lib.is_y(v) ||
           lib.is_planar_rgb(v) || lib.is_planar_rgba(v);
  };
  if (!is_supported_planar(vi)) {
    AVS_Value arg;
    lib.set_to_clip(&arg, clip);
    constexpr int kAvsCsYuv = 1 << 29;
    const bool is_yuv_src = (vi->pixel_type & kAvsCsYuv) != 0;
    AVS_Value conv = lib.invoke(env, is_yuv_src ? "ConvertToYUV422" : "ConvertToPlanarRGB", arg, nullptr);
    if (!is_clip(conv)) {
      lib.release_value(conv);
      conv = lib.invoke(env, is_yuv_src ? "ConvertToYUV444" : "ConvertToYUV422", arg, nullptr);
    }
    if (!is_clip(conv)) {
      lib.release_value(conv);
      conv = lib.invoke(env, "ConvertToYUV444", arg, nullptr);
    }
    lib.release_value(arg);
    if (is_clip(conv)) {
      lib.release_clip(clip);
      clip = lib.take_clip(conv, env);
      vi = lib.get_video_info(clip);
    }
    lib.release_value(conv);
  }

  core::VideoMetadata meta;
  meta.width = vi->width;
  meta.height = vi->height;
  meta.fps_num = vi->fps_numerator;
  meta.fps_den = vi->fps_denominator;
  meta.num_frames = vi->num_frames;
  meta.bit_depth = lib.bits_per_component(vi);
  const int comp_sz = lib.component_size(vi);
  meta.sample_type = (comp_sz == 1) ? core::SampleType::UInt8
                                    : (comp_sz == 2 ? core::SampleType::UInt16
                                                    : core::SampleType::Float32);

  if (lib.is_420(vi)) meta.format = core::PixelFormat::YUV420;
  else if (lib.is_422(vi)) meta.format = core::PixelFormat::YUV422;
  else if (lib.is_444(vi)) meta.format = core::PixelFormat::YUV444;
  else if (lib.is_y(vi)) meta.format = core::PixelFormat::Gray;
  else if (lib.is_planar_rgb(vi) || lib.is_planar_rgba(vi)) {
    meta.format = core::PixelFormat::PlanarRGB;
    meta.matrix = core::ColorMatrix::IdentityRGB;
    meta.range = core::ColorRange::Full;
  } else {
    lib.release_clip(clip);
    lib.delete_script_environment(env);
    return std::unexpected("Unsupported AviSynth pixel format");
  }

  if (AVS_VideoFrame* f0 = lib.get_frame(clip, 0)) {
    map_itu_props(lib, env, f0, meta);
    lib.release_video_frame(f0);
  }
  return std::make_unique<AvsVideoSource>(env, clip, meta, std::move(desc));
}

void maybe_autoload_bundled_ffms2(const AvsLibrary& lib, AVS_ScriptEnvironment* env) {
  if (!env || lib.function_exists(env, "FFVideoSource")) return;
  const auto dll = find_bundled_ffms2_dll();
  if (dll.empty()) return;
  const std::string dll_str = dll.string();
  AVS_Value loaded = lib.invoke(env, "LoadPlugin", make_string(dll_str.c_str()), nullptr);
  lib.release_value(loaded);
}

}  // namespace

std::expected<std::unique_ptr<IVideoSource>, std::string> open_avs_script(
    const std::filesystem::path& path) {
  const auto& lib = load_avisynth();
  if (!lib.loaded()) return std::unexpected("avisynth.dll could not be loaded");
  AVS_ScriptEnvironment* env = lib.create_script_environment(AVS_INTERFACE_V6);
  if (!env) return std::unexpected("Failed to create AviSynth+ script environment");
  maybe_autoload_bundled_ffms2(lib, env);
  auto abs_path = std::filesystem::absolute(path);
  auto parent_str = abs_path.parent_path().string();
  if (!parent_str.empty()) lib.set_working_dir(env, parent_str.c_str());
  auto path_str = abs_path.string();
  AVS_Value res = lib.invoke(env, "Import", make_string(path_str.c_str()), nullptr);
  return finalize_clip(env, res, "AviSynth+ (.avs)");
}

std::expected<std::unique_ptr<IVideoSource>, std::string> open_container_via_avs(
    const std::filesystem::path& path) {
  const auto& lib = load_avisynth();
  if (!lib.loaded()) return std::unexpected("avisynth.dll unavailable");
  auto abs_str = std::filesystem::absolute(path).string();

  struct PluginTry {
    const char* fn;
    const char* opt_name;
    AVS_Value opt_val;
    const char* label;
  };
  const PluginTry tries[] = {
      {"FFVideoSource", nullptr, AVS_Value{}, "AviSynth+ (FFVideoSource)"},
      {"FFVideoSource", "cache", make_bool(false), "AviSynth+ (FFVideoSource)"},
      {"LWLibavVideoSource", "cache", make_bool(false), "AviSynth+ (L-SMASH)"},
      {"BSSource", "cachemode", make_int(0), "AviSynth+ (BestSource)"},
  };
  std::string last_err = "No AviSynth+ source filter (FFVideoSource/LSMASH/BSSource) succeeded";
  for (const auto& t : tries) {
    AVS_ScriptEnvironment* env = lib.create_script_environment(AVS_INTERFACE_V6);
    if (!env) continue;
    if (std::strcmp(t.fn, "FFVideoSource") == 0) maybe_autoload_bundled_ffms2(lib, env);
    if (!lib.function_exists(env, t.fn)) {
      lib.delete_script_environment(env);
      continue;
    }
    AVS_Value res;
    if (t.opt_name == nullptr) {
      res = lib.invoke(env, t.fn, make_string(abs_str.c_str()), nullptr);
    } else {
      AVS_Value args[2] = {make_string(abs_str.c_str()), t.opt_val};
      const char* names[2] = {nullptr, t.opt_name};
      res = lib.invoke(env, t.fn, make_array(args, 2), names);
    }
    auto out = finalize_clip(env, res, t.label);
    if (out.has_value()) return out;
    last_err = out.error();
  }
  return std::unexpected(last_err);
}

}  // namespace fidelis::io
