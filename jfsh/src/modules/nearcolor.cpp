// The colour mapping in this file is derived from zsh 5.9's
// Src/Modules/nearcolor.c.  zsh's copyright and licence:
//
// Copyright (c) 2018 Oliver Kiddle
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Oliver Kiddle or the Zsh Development Group be liable to
// any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Oliver Kiddle and the Zsh Development Group have been advised of
// the possibility of such damage.
//
// Oliver Kiddle and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Oliver Kiddle and the Zsh
// Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/nearcolor.h>

#include <cmath>

#include <jfsh/core/aliases.h>
#include <jfsh/editor/highlight.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>
#include <jfsh/modules/terminfo.h>
#include <jfsh/prompt/prompt.h>

// zsh/nearcolor: truecolour prompt colours shown as the nearest palette
// colour, as zsh's getnearestcolor: the 256- or 88-colour palette by
// CIELab distance, or no colour (the default) for a terminal with another
// number of colours.

namespace jfsh {

namespace {

struct Cielab {
  double L, a, b;
};

// The square of the distance (enough for comparing).
double deltae(const Cielab& l1, const Cielab& l2) {
  return s::pow(l1.L - l2.L, 2) + s::pow(l1.a - l2.a, 2) + s::pow(l1.b - l2.b, 2);
}

Cielab rgb_to_lab(int red, int green, int blue) {
  auto linear = [](double c) {
    c /= 255.0;
    return 100.0 * (c > 0.04045 ? s::pow((c + 0.055) / 1.055, 2.4) : c / 12.92);
  };
  double R = linear(red), G = linear(green), B = linear(blue);
  // Observer = 2 degrees, illuminant = D65.
  double X = (R * 0.4124 + G * 0.3576 + B * 0.1805) / 95.047;
  double Y = (R * 0.2126 + G * 0.7152 + B * 0.0722) / 100.0;
  double Z = (R * 0.0193 + G * 0.1192 + B * 0.9505) / 108.883;
  auto f = [](double t) {
    return t > 0.008856 ? s::pow(t, 1.0 / 3.0) : (7.787 * t) + (16.0 / 116.0);
  };
  X = f(X);
  Y = f(Y);
  Z = f(Z);
  return {(116.0 * Y) - 16.0, 500.0 * (X - Y), 200.0 * (Y - Z)};
}

// zsh's mapRGBto256 and mapRGBto88: the colour cube (`cube` levels a
// side) and then the greys, each grey tried once.
template <s::size_t N>
int map_rgb(int red, int green, int blue, const int (&component)[N], int cube, int grey_base) {
  Cielab orig = rgb_to_lab(red, green, blue);
  double bestl = -1;
  int comp_r = 0, comp_g = 0, comp_b = 0;
  for (int r = 0; r < static_cast<int>(N); ++r)
    for (int g = 0; g < cube; ++g)
      for (int b = 0; b < cube; ++b) {
        if (r >= cube) g = b = r;   // on to the greys
        double nextl = deltae(orig, rgb_to_lab(component[r], component[g], component[b]));
        if (nextl < bestl or bestl < 0) {
          bestl = nextl;
          comp_r = r;
          comp_g = g;
          comp_b = b;
        }
      }
  return comp_r >= cube ? grey_base + comp_r
                        : 16 + (comp_r * cube * cube) + (comp_g * cube) + comp_b;
}

int map_rgb_to_256(int r, int g, int b) {
  static constexpr int component[] = {
    0, 0x5f, 0x87, 0xaf, 0xd7, 0xff,
    0x8, 0x12, 0x1c, 0x26, 0x30, 0x3a, 0x44, 0x4e,
    0x58, 0x62, 0x6c, 0x76, 0x80, 0x8a, 0x94, 0x9e,
    0xa8, 0xb2, 0xbc, 0xc6, 0xd0, 0xda, 0xe4, 0xee,
  };
  return map_rgb(r, g, b, component, 6, 226);
}

int map_rgb_to_88(int r, int g, int b) {
  static constexpr int component[] = {
    0, 0x8b, 0xcd, 0xff, 0x2e, 0x5c, 0x8b, 0xa2, 0xb9, 0xd0, 0xe7,
  };
  return map_rgb(r, g, b, component, 4, 77);
}

}  // namespace

void register_nearcolor_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/nearcolor", [](ModuleFeatures& out, ExecContext& ctx) {
    ExecContext* ctxp = &ctx;
    // zsh's getnearestcolor (the get_color_attr hook): by the terminal's
    // number of colours (tccolours), -1 for none; highlights read as it.
    NearestColour = [ctxp](unsigned r, unsigned g, unsigned b) {
      int colours = term_colors(param_or(ctxp->params, "TERM"));
      int ri = static_cast<int>(r), gi = static_cast<int>(g), bi = static_cast<int>(b);
      return colours == 256 ? map_rgb_to_256(ri, gi, bi)
           : colours == 88  ? map_rgb_to_88(ri, gi, bi)
                            : -1;
    };
    truecolor_mapper = [](unsigned r, unsigned g, unsigned b, bool fg) -> str {
      int n = NearestColour(r, g, b);
      if (n < 0) return {};
      return "\x1b[" + s::to_string(fg ? 38 : 48) + ";5;" + s::to_string(n) + "m";
    };
    out.on_unload = [] {
      truecolor_mapper = nullptr;
      NearestColour    = nullptr;
    };
  });
}

}  // namespace jfsh
