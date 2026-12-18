#include "gui_app.hpp"
#include "fidelis_test.hpp"

#include <windows.h>
#include <d2d1.h>
#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;
using namespace fidelis::gui;

namespace {

void write_small_banded_y4m(const fs::path& p, int w, int h, int frames) {
  std::ofstream ofs(p, std::ios::binary);
  ofs << "YUV4MPEG2 W" << w << " H" << h << " F24:1 Ip A1:1 C420mpeg2\n";
  std::vector<uint8_t> ybuf(static_cast<size_t>(w * h));
  std::vector<uint8_t> cbuf(static_cast<size_t>((w / 2) * (h / 2)), 128);
  for (int f = 0; f < frames; ++f) {
    ofs << "FRAME\n";
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const float t = static_cast<float>(x) / static_cast<float>(w - 1);
        float yv = (f < 8) ? (100.0f + t * 50.0f) : (22.0f + (std::floor(t * 9.0f + 0.5f) / 9.0f) * 42.0f);
        ybuf[static_cast<size_t>(y * w + x)] = static_cast<uint8_t>(std::clamp(std::lround(yv), 16L, 235L));
      }
    }
    ofs.write(reinterpret_cast<const char*>(ybuf.data()), static_cast<std::streamsize>(ybuf.size()));
    ofs.write(reinterpret_cast<const char*>(cbuf.data()), static_cast<std::streamsize>(cbuf.size()));
    ofs.write(reinterpret_cast<const char*>(cbuf.data()), static_cast<std::streamsize>(cbuf.size()));
  }
}

}  // namespace

FIDELIS_TEST(headless_direct2d_wic_render_and_hit_dispatch) {
  const HRESULT hr_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  REQUIRE(SUCCEEDED(hr_com) || hr_com == RPC_E_CHANGED_MODE);

  const fs::path dir = fs::temp_directory_path() / "fidelis_gui_render_test";
  fs::remove_all(dir);
  fs::create_directories(dir);
  const fs::path y4m = dir / "banded_render.y4m";
  write_small_banded_y4m(y4m, 256, 144, 16);

  {
    ComPtr<ID2D1Factory> d2d;
    REQUIRE(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.put())));

    ComPtr<IWICImagingFactory> wic;
    REQUIRE(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put()))));

    const UINT W = 1360, H = 860;
    ComPtr<IWICBitmap> wic_bmp;
    REQUIRE(SUCCEEDED(wic->CreateBitmap(W, H, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, wic_bmp.put())));

    const D2D1_RENDER_TARGET_PROPERTIES rt_props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1RenderTarget> rt;
    REQUIRE(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(wic_bmp.get(), rt_props, rt.put())));

    GuiApp app;
    REQUIRE(app.panels().init_fonts());
    app.state().active_tab = ActiveTab::Band;
    app.state().add_dropped_files({y4m});
    REQUIRE(app.state().start_run());
    app.state().wait_for_worker();
    REQUIRE(app.state().band_result.has_value());
    REQUIRE(!app.state().band_result->reports[0].banded_ranges.empty());

    auto draw_once = [&]() {
      rt->BeginDraw();
      app.panels().render(rt.get(), D2D1::SizeF(static_cast<float>(W), static_cast<float>(H)),
                          app.state(), 420.0f, 220.0f);
      REQUIRE(SUCCEEDED(rt->EndDraw()));
    };

    // Render all 4 Inspector view modes in Band tab
    for (int m = 0; m < 4; ++m) {
      app.state().view_mode = static_cast<InspectorViewMode>(m);
      app.state().frame_dirty = true;
      draw_once();
    }

    // Verify synthetic hit-tested interactions: increment DarkShadowLuma category ID (1 -> 2)
    const int before_cat = app.state().cr_config.category_ids[0];
    bool clicked_cat_plus = false;
    for (float y = 400.0f; y < 780.0f && !clicked_cat_plus; y += 6.0f) {
      if (auto h = app.panels().hit_test(332.0f, y); h && h->id == HitId::BtnCatIdPlus && h->p0 == 0) {
        REQUIRE(app.dispatch_hit(*h, false));
        clicked_cat_plus = true;
      }
    }
    REQUIRE(clicked_cat_plus);
    REQUIRE(app.state().cr_config.category_ids[0] == before_cat + 1);

    // Switch to Check tab via header button hit test and render
    auto h_chk = app.panels().hit_test(240.0f, 20.0f);
    REQUIRE(h_chk.has_value() && h_chk->id == HitId::TabCheck);
    REQUIRE(app.dispatch_hit(*h_chk, false));
    REQUIRE(app.state().active_tab == ActiveTab::Check);
    draw_once();

    // Keyboard shortcuts including '5' -> Edge Strips view + Dirty Lines tab hit dispatch
    REQUIRE(app.handle_key_down('3', false, false));
    REQUIRE(app.state().view_mode == InspectorViewMode::HistogramLuma);
    REQUIRE(app.handle_key_down('5', false, false));
    REQUIRE(app.state().view_mode == InspectorViewMode::EdgeStrips);
    REQUIRE(app.handle_key_down(VK_RIGHT, false, false));

    auto h_lines = app.panels().hit_test(600.0f, 20.0f);
    REQUIRE(h_lines.has_value() && h_lines->id == HitId::TabLines);
    REQUIRE(app.dispatch_hit(*h_lines, false));
    REQUIRE(app.state().active_tab == ActiveTab::Lines);
    app.state().add_dropped_files({y4m});
    REQUIRE(app.state().start_run());
    app.state().wait_for_worker();
    REQUIRE(app.state().lines_result.has_value());
    draw_once();
    int ix = -1, iy = -1;
    REQUIRE(app.panels().dip_to_image_pixel(640.0f, 150.0f, app.state(), ix, iy));
    REQUIRE(ix >= 0 && iy >= 0);

    // Verify dynamic "Update to vX.Y.Z" header action renders and hit-tests cleanly
    fidelis::core::update::Check mock_chk;
    mock_chk.current = {1, 1, 0};
    mock_chk.release.tag = "v99.0.0";
    mock_chk.release.version = {99, 0, 0};
    app.state().available_update = mock_chk;
    app.state().update_phase = GuiUpdatePhase::Available;
    app.state().update_status_label = "v99.0.0 available";
    draw_once();
    auto h_upd = app.panels().hit_test(static_cast<float>(W) - 40.0f, 20.0f);
    REQUIRE(h_upd.has_value() && h_upd->id == HitId::BtnCheckUpdate);

    // Verify offscreen WIC bitmap contains actual non-uniform rendered pixels
    {
      WICRect lock_r{0, 0, static_cast<INT>(W), static_cast<INT>(H)};
      ComPtr<IWICBitmapLock> lock;
      REQUIRE(SUCCEEDED(wic_bmp->Lock(&lock_r, WICBitmapLockRead, lock.put())));
      UINT buf_sz = 0;
      BYTE* ptr = nullptr;
      REQUIRE(SUCCEEDED(lock->GetDataPointer(&buf_sz, &ptr)));
      REQUIRE(ptr != nullptr && buf_sz >= W * H * 4);
      int distinct_lum = 0;
      uint8_t prev = ptr[0];
      for (UINT i = 0; i < buf_sz; i += 64) {
        if (ptr[i] != prev) { ++distinct_lum; prev = ptr[i]; }
      }
      REQUIRE(distinct_lum > 50);
    }

    app.panels().discard_device_resources();
    rt.reset();
    wic_bmp.reset();
    wic.reset();
    d2d.reset();
  }

  fs::remove_all(dir);
  if (SUCCEEDED(hr_com)) CoUninitialize();
}
