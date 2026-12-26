// Controller buttons as pictures. Each is a texture of its own and one order to draw: made of small rectangles, as before, three buttons filled the game's list of things to draw
// and all that came after them, texts too, was missing.
//   PlayStation: a cross, b circle, c square, d triangle, e L1, f R1, g L2, h R2, y Select/Create, o Start/Options
//   Xbox: A, B, C (X), D (Y), i LB, j RB, k LT, l RT, z Back, s Start
//   both: m n q sticks, u v w x D-pad up down left right, H the D-pad itself
// The pictures travel inside the mod (glyphs_data.h, made by tools/make-glyphs.sh from assets/glyphs). One of the player's own in <game>\glyphs\xbox\A.png or <game>\glyphs\ps3\cross.png
// is used instead when it is there. They are read with the decoder of Windows (also in Wine and Proton).
// Before this file each mod says what its game needs: GLYPH_TABLE (place of the list of textures in a material, 0: look for it), GLYPH_MATERIAL, GLYPH_IMAGE (sizes), GLYPH_TEXTURE
// (place of the texture in an image), GLYPH_ENTRY_IMAGE, GLYPH_FONTS and GLYPH_L1 (sizes of its console version), glyph_like(), glyph_quad(), glyph_pad_ps(), capital_place().
#pragma once
#include <d3d9.h>
#include <objbase.h>
#include <wincodec.h>
#include "glyphs_data.h"
extern char g_dir[MAX_PATH];
struct Glyph {
  int w = 0, h = 0;
  uint8_t* px = nullptr;  // BGRA, not multiplied by its alpha
  IDirect3DTexture9* texture = nullptr;
  IDirect3DDevice9* device = nullptr;
  alignas(16) uint8_t material[GLYPH_MATERIAL] = {}, image[GLYPH_IMAGE] = {}, entry[16] = {};
};
Glyph g_glyphs[2][128];
int g_glyphHint = -1;  // the pad which the text being drawn names by its other buttons: 1 PlayStation, 0 Xbox, -1 none
int glyph_text_style(const char* s) {
  for (const char* m = s ? strchr(s, '\x01') : nullptr; m && m[1]; m = strchr(m + 2, '\x01')) {
    if (strchr("abcdefghyo", m[1])) return 1;
    if (strchr("ABCDijklzs", m[1])) return 0;
  }
  return -1;
}
struct GlyphHint {  // while a text is measured or drawn
  explicit GlyphHint(const char* s) { g_glyphHint = glyph_text_style(s); }
  ~GlyphHint() { g_glyphHint = -1; }
};
bool glyph_style(char id) {  // true: PlayStation. What both pads have follows the rest of the text, else the pad of whom it is drawn for
  if (strchr("abcdefghyo", id)) return true;
  if (strchr("ABCDijklzs", id)) return false;
  return g_glyphHint >= 0 ? g_glyphHint == 1 : glyph_pad_ps();
}
const char* glyph_file(char id, bool ps) {
  static const struct { char id; const char *xbox, *ps3; } names[] = {
      {'A', "A", nullptr}, {'B', "B", nullptr}, {'C', "X", nullptr}, {'D', "Y", nullptr}, {'a', nullptr, "cross"}, {'b', nullptr, "circle"},
      {'c', nullptr, "square"}, {'d', nullptr, "triangle"}, {'e', nullptr, "L1"}, {'f', nullptr, "R1"}, {'g', nullptr, "L2"}, {'h', nullptr, "R2"},
      {'i', "LB", nullptr}, {'j', "RB", nullptr}, {'k', "LT", nullptr}, {'l', "RT", nullptr}, {'m', "LS", "L3"}, {'n', "RS", "R3"},
      {'u', "dpad_up", "dpad_up"}, {'v', "dpad_down", "dpad_down"}, {'w', "dpad_left", "dpad_left"}, {'x', "dpad_right", "dpad_right"},
      {'y', nullptr, "select"}, {'o', nullptr, "start"}, {'z', "back", nullptr}, {'s', "start", nullptr}, {'q', "LS", "L3"}, {'H', "hud_dpad", "hud_dpad"}};
  for (const auto& n : names)
    if (n.id == id) return ps ? n.ps3 : n.xbox;
  return nullptr;
}
void glyph_decode(Glyph& g, IWICImagingFactory* f, IWICBitmapDecoder* d) {
  IWICBitmapFrameDecode* frame = nullptr;
  IWICFormatConverter* as = nullptr;
  UINT w = 0, h = 0;
  if (SUCCEEDED(d->GetFrame(0, &frame)) && SUCCEEDED(f->CreateFormatConverter(&as)) &&
      SUCCEEDED(as->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) && SUCCEEDED(as->GetSize(&w, &h)) && w && h &&
      w <= 1024 && h <= 1024) {
    g.px = static_cast<uint8_t*>(malloc(size_t(w) * h * 4));
    if (g.px && SUCCEEDED(as->CopyPixels(nullptr, w * 4, w * h * 4, g.px))) g.w = int(w), g.h = int(h);
    else free(g.px), g.px = nullptr;
  }
  if (as) as->Release();
  if (frame) frame->Release();
}
void glyph_load(Glyph& g, const char* path, const char* key) {  // the player's own file first, else the one inside the mod
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  IWICImagingFactory* f = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, reinterpret_cast<void**>(&f)))) {
    wchar_t wide[MAX_PATH + 40];
    IWICBitmapDecoder* d = nullptr;
    if (MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH + 40) && GetFileAttributesW(wide) != INVALID_FILE_ATTRIBUTES &&
        SUCCEEDED(f->CreateDecoderFromFilename(wide, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)))
      glyph_decode(g, f, d);
    if (d) d->Release(), d = nullptr;
    for (const GlyphFile& e : kGlyphFiles)
      if (!g.px && !strcmp(e.name, key)) {
        IWICStream* s = nullptr;
        if (SUCCEEDED(f->CreateStream(&s)) && SUCCEEDED(s->InitializeFromMemory(const_cast<BYTE*>(e.data), e.size)) &&
            SUCCEEDED(f->CreateDecoderFromStream(s, nullptr, WICDecodeMetadataCacheOnDemand, &d)))
          glyph_decode(g, f, d);
        if (d) d->Release(), d = nullptr;
        if (s) s->Release();
      }
    f->Release();
  }
  if (SUCCEEDED(com)) CoUninitialize();
}
Glyph* glyph_for(char id, bool ps) {  // nullptr: there is no such picture
  static bool tried[2][128];
  const int i = uint8_t(id) & 127;
  Glyph& g = g_glyphs[ps][i];
  if (!tried[ps][i]) {
    tried[ps][i] = true;
    if (const char* const name = glyph_file(id, ps)) {
      char path[MAX_PATH + 40], key[64];
      snprintf(path, sizeof path, "%sglyphs\\%s\\%s.png", g_dir, ps ? "ps3" : "xbox", name);
      snprintf(key, sizeof key, "%s/%s", ps ? "ps3" : "xbox", name);
      glyph_load(g, path, key);
      if (!g.px) logf("button picture %s: FAILED", key);
    }
  }
  return g.px ? &g : nullptr;
}
// As large as on the consoles, from the tables of their fonts: size of the picture and room for it, in points of the font. How large that is on the screen follows from the capitals, which are
// drawn differently on the PC: there their height is known, too. All of it stands in the middle of the capitals.
struct GlyphBox { float w, h, room; };
float glyph_capital(void* font, bool* large) {  // height of a "B" in the same font of the console
  const char* const name = font ? *static_cast<const char* const*>(font) : nullptr;
  static const struct { const char* name; float high; bool large; } fonts[] = GLYPH_FONTS;
  for (const auto& f : fonts)
    if (name && !_stricmp(name, f.name)) return *large = f.large, f.high;
  return *large = false, 19.f;
}
GlyphBox glyph_box(char id, void* font) {  // at text scale 1; tall: the capitals of this font here
  bool large = false;
  float middle, tall;
  capital_place(font, &middle, &tall);
  const float unit = tall / glyph_capital(font, &large);
  const bool ps = glyph_style(id);
  GlyphBox b = {32, 32, 32};
  if (strchr("ABCDabcd", id)) b = large ? GlyphBox{40, 40, 42} : ps ? GlyphBox{31, 31, 32} : GlyphBox{28, 28, 32};
  else if (strchr("ef", id)) b = GLYPH_L1;
  else if (strchr("gh", id)) b = {32, 28, 32};
  else if (strchr("ij", id)) b = {32, 24, 32};
  else if (strchr("kl", id)) b = {24, 32, 32};
  else if (strchr("mnq", id)) b = ps ? GlyphBox{57, 28, 58} : GlyphBox{52, 32, 54};
  else if (strchr("yo", id)) b = {32, 19, 32};
  else if (strchr("zs", id)) b = {32, 27, 32};
  if (const Glyph* const g = glyph_for(id, ps)) b.h = b.w * float(g->h) / float(g->w);  // a picture of the player's own may have another shape
  return {b.w * unit, b.h * unit, b.room * unit};
}
// Smaller and smaller copies for the card to choose from. A colour counts by how much of it is seen, or the edges would turn dark.
void glyph_halve(const uint8_t* from, int w, int h, uint8_t* to, int w2, int h2) {
  for (int y = 0; y < h2; y++)
    for (int x = 0; x < w2; x++) {
      const float x0 = float(x) * float(w) / float(w2), x1 = float(x + 1) * float(w) / float(w2), y0 = float(y) * float(h) / float(h2), y1 = float(y + 1) * float(h) / float(h2);
      float sum[4] = {}, plain[3] = {}, area = 0;
      for (int sy = int(y0); sy < h && float(sy) < y1; sy++)
        for (int sx = int(x0); sx < w && float(sx) < x1; sx++) {
          const float part = (fminf(float(sx + 1), x1) - fmaxf(float(sx), x0)) * (fminf(float(sy + 1), y1) - fmaxf(float(sy), y0));
          const uint8_t* const p = from + (sy * w + sx) * 4;
          for (int k = 0; k < 3; k++) sum[k] += float(p[k]) * float(p[3]) * part, plain[k] += float(p[k]) * part;
          sum[3] += float(p[3]) * part, area += part;
        }
      uint8_t* const o = to + (y * w2 + x) * 4;
      for (int k = 0; k < 3; k++) o[k] = uint8_t((sum[3] > 0 ? sum[k] / sum[3] : plain[k] / area) + 0.5f);
      o[3] = uint8_t(sum[3] / area + 0.5f);
    }
}
bool glyph_texture(Glyph& g, IDirect3DDevice9* device) {
  UINT levels = 1;
  for (int m = g.w > g.h ? g.w : g.h; m > 1; m /= 2) levels++;
  HRESULT r = device->CreateTexture(UINT(g.w), UINT(g.h), levels, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g.texture, nullptr);
  if (FAILED(r)) r = device->CreateTexture(UINT(g.w), UINT(g.h), levels, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g.texture, nullptr);
  if (FAILED(r)) return logf("texture of a button: FAILED %lx", (unsigned long)r), g.texture = nullptr, false;
  auto* const small = static_cast<uint8_t*>(malloc(size_t(g.w) * size_t(g.h) * 4));
  for (UINT i = 0; small && i < levels; i++) {
    const int w = g.w >> i ? g.w >> i : 1, h = g.h >> i ? g.h >> i : 1;
    glyph_halve(g.px, g.w, g.h, small, w, h);
    D3DLOCKED_RECT to;
    if (FAILED(g.texture->LockRect(i, &to, nullptr, 0))) continue;
    for (int y = 0; y < h; y++) memcpy(static_cast<uint8_t*>(to.pBits) + y * to.Pitch, small + y * w * 4, size_t(w) * 4);
    g.texture->UnlockRect(i);
  }
  free(small);
  g.device = device;
  return true;
}
void glyphs_forget(bool release) {  // before the picture is set up anew: they belong to the device they were made on
  for (auto& set : g_glyphs)
    for (Glyph& g : set) {
      if (g.texture && release) g.texture->Release();
      g.texture = nullptr;
    }
}
int glyph_table(const uint8_t* material) {  // where a material has its list of textures: the first one's image holds something of Direct3D
  if (GLYPH_TABLE) return GLYPH_TABLE;
  static int found = 0;
  const auto readable = [](uintptr_t p) { return p > 0x10000 && !(p & (sizeof(void*) - 1)) && !IsBadReadPtr(reinterpret_cast<void*>(p), 16); };
  for (int o = 0x40; !found && o + int(sizeof(void*)) <= GLYPH_MATERIAL; o += int(sizeof(void*))) {
    const uintptr_t list = *reinterpret_cast<const uintptr_t*>(material + o);
    const uintptr_t image = readable(list) ? *reinterpret_cast<uintptr_t*>(list + GLYPH_ENTRY_IMAGE) : 0;
    const uintptr_t texture = readable(image) ? *reinterpret_cast<uintptr_t*>(image + GLYPH_TEXTURE) : 0;
    const uintptr_t calls = readable(texture) ? *reinterpret_cast<uintptr_t*>(texture) : 0;
    HMODULE of = nullptr;
    char name[MAX_PATH] = "";
    if (calls && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const char*>(calls), &of) &&
        GetModuleFileNameA(of, name, sizeof name) && strstr(_strlwr(name), "d3d9"))
      found = o, logf("materials have their textures at +%x", o);
  }
  return found;
}
bool glyph_draw(char id, float x, float y, float w, float h, float alpha) {  // in pixels of the screen
  Glyph* const g = glyph_for(id, glyph_style(id));
  const auto* const like = static_cast<const uint8_t*>(glyph_like());
  const int table = g && like ? glyph_table(like) : 0;
  if (!table) return false;
  const uint8_t* const entry = *reinterpret_cast<uint8_t* const*>(like + table);
  const uint8_t* const image = entry ? *reinterpret_cast<uint8_t* const*>(entry + GLYPH_ENTRY_IMAGE) : nullptr;
  auto* const plain = image ? *reinterpret_cast<IDirect3DBaseTexture9* const*>(image + GLYPH_TEXTURE) : nullptr;
  IDirect3DDevice9* device = nullptr;
  if (!plain || FAILED(plain->GetDevice(&device))) return false;
  device->Release();
#ifdef GLYPH_TEST
  static bool told = false;
  D3DDEVICE_CREATION_PARAMETERS made;
  if (!told && SUCCEEDED(device->GetCreationParameters(&made))) told = true, logf("device made with %lx, from here %s", made.BehaviorFlags, made.BehaviorFlags & D3DCREATE_MULTITHREADED ? "allowed" : "NOT ALLOWED");
#endif
  if (g->texture && g->device != device) glyphs_forget(false);
  if (!g->texture && !glyph_texture(*g, device)) return false;
  uint8_t material[GLYPH_MATERIAL], picture[GLYPH_IMAGE], list[16];  // like the game's plain one, with our texture
  memcpy(material, like, sizeof material), memcpy(picture, image, sizeof picture), memcpy(list, entry, sizeof list);
  *reinterpret_cast<void**>(material + table) = g->entry;
  *reinterpret_cast<void**>(list + GLYPH_ENTRY_IMAGE) = g->image;
  list[6] = 0xf2;  // how it is read: between the points and between the copies, not beyond the edges
  *reinterpret_cast<void**>(picture + GLYPH_TEXTURE) = g->texture;
  if (memcmp(picture, g->image, sizeof picture)) memcpy(g->image, picture, sizeof picture);
  if (memcmp(list, g->entry, sizeof list)) memcpy(g->entry, list, sizeof list);
  if (memcmp(material, g->material, sizeof material)) memcpy(g->material, material, sizeof material);
  const float c[4] = {1, 1, 1, alpha};
  glyph_quad(x, y, w, h, c, g->material);
  return true;
}
