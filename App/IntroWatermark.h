#pragma once

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>

namespace IntroWatermark
{
	constexpr float Duration = 4.6f;
	constexpr ImU32 CardBGCol = IM_COL32(0x2A, 0x36, 0x31, 0xFF);
	constexpr ImU32 CardTextCol = IM_COL32_WHITE;

	// the extent of the watermark when drawing. this gets used for drawing the blur behind the card
	struct Band
	{
		bool active = false;
		float y0 = 0.f;
		float y1 = 0.f;
	};

	namespace
	{
		constexpr float PI = 3.1415926535f;
		constexpr float TAU = PI * 2.0f; // i swear to god if one of you guys say "IS THAT A TAU REFERENCE" i will explode
		constexpr float LogoRotation = -45.0f * PI / 180.0f;

		// where the bright head sits inside the icon, as a fraction of the icon size, measured
		// from the icon's center (before rotation)
		constexpr float HeadU = 0.205f;
		constexpr float HeadV = 0.195f;

		// distance from the head back to the tail tip, as a fraction of the icon size
		constexpr float HeadToTail = 0.86f;

		inline float Clamp01(float v) { return std::clamp(v, 0.f, 1.f); }
		inline float Seg(float t, float a, float b) { return Clamp01((t - a) / (b - a)); }
		inline float EaseOutCubic(float x) { float i = 1.f - x; return 1.f - i * i * i; }
		inline float EaseInCubic(float x) { return x * x * x; }
		inline float EaseOutExpo(float x) { return x >= 1.f ? 1.f : 1.f - std::pow(2.f, -10.f * x); }

		inline ImU32 Col(const ImVec4& c, float a)
		{
			return IM_COL32((int)(Clamp01(c.x) * 255.f + 0.5f), (int)(Clamp01(c.y) * 255.f + 0.5f),
				(int)(Clamp01(c.z) * 255.f + 0.5f), (int)(Clamp01(a) * 255.f + 0.5f));
		}

		// trims whole UTF-8 codepoints from the end until it fits, then adds "..."
		inline std::string Ellipsize(ImFont* font, float size, std::string s, float maxW)
		{
			auto width = [&](const std::string& str) {
				return font->CalcTextSizeA(size, FLT_MAX, 0.f, str.c_str()).x;
				};
			if (width(s) <= maxW) return s;
			while (!s.empty())
			{
				do { s.pop_back(); } while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80);
				if (width(s + "...") <= maxW) break;
			}
			return s + "...";
		}

		// text that is only visible left of revealRight (the comet pulls this edge along)
		inline void DrawRevealedText(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, float revealRight,
			const std::string& text, const ImU32 color, float alpha)
		{
			if (revealRight <= pos.x) return;
			const ImVec2 sz = font->CalcTextSizeA(size, FLT_MAX, 0.f, text.c_str());
			dl->PushClipRect(ImVec2(pos.x - 4.f, pos.y - 4.f), ImVec2(revealRight, pos.y + sz.y + 4.f), true);
			dl->AddText(font, size, pos, Utils::BlendAlpha(color, alpha, Utils::ABGR), text.c_str());
			dl->PopClipRect();
		}

		// soft glow that would be used around the "comet", when it flies in
		inline void DrawGlow(ImDrawList* dl, ImVec2 center, float radius, const ImU32 color, float peakAlpha)
		{
			constexpr int Segments = 48;
			constexpr int Rings = 16;
			const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();

			dl->PrimReserve(3 * Segments + 6 * Segments * (Rings - 1), 1 + Rings * Segments);
			const unsigned int base = dl->_VtxCurrentIdx;

			// vertex 0 is the center, then [Rings] rings of Segments vertices each, going outward
			dl->PrimWriteVtx(center, uv, Utils::BlendAlpha(color, peakAlpha, Utils::ABGR));
			for (int r = 1; r <= Rings; r++)
			{
				const float d = (float)r / Rings;
				const float f = 1.f - d;
				// smoothstep falloff
				const ImU32 c = Utils::BlendAlpha(color, peakAlpha * f * f * (3.f - 2.f * f), Utils::ABGR);
				for (int i = 0; i < Segments; i++)
				{
					const float a = TAU * (float)i / Segments;
					dl->PrimWriteVtx(ImVec2(center.x + std::cos(a) * radius * d, center.y + std::sin(a) * radius * d), uv, c);
				}
			}

			auto idx = [&](int ring, int i) { return (ImDrawIdx)(base + 1 + (ring - 1) * Segments + i % Segments); };

			// triangle fan from the center to the first ring
			for (int i = 0; i < Segments; i++)
			{
				dl->PrimWriteIdx((ImDrawIdx)base);
				dl->PrimWriteIdx(idx(1, i));
				dl->PrimWriteIdx(idx(1, i + 1));
			}
			// a quad (two triangles) per segment between each pair of neighbouring rings
			for (int r = 1; r < Rings; r++)
			{
				for (int i = 0; i < Segments; i++)
				{
					dl->PrimWriteIdx(idx(r, i));     dl->PrimWriteIdx(idx(r + 1, i));     dl->PrimWriteIdx(idx(r + 1, i + 1));
					dl->PrimWriteIdx(idx(r, i));     dl->PrimWriteIdx(idx(r + 1, i + 1)); dl->PrimWriteIdx(idx(r, i + 1));
				}
			}
		}
	
		// the comet trail that gets drawn behind the comet; expected to be soft triangles stacked on one another.
		inline void DrawTrail(ImDrawList* dl, float hx, float hy, float logoSize, float trailLen,
			const ImU32& cyan, const ImU32& cyanHot, float alpha)
		{
			struct Layer { float halfHeight, lengthFrac, alpha; };
			static const Layer layers[] = {
				{ 0.30f, 0.30f, 0.09f },
				{ 0.20f, 0.50f, 0.11f },
				{ 0.12f, 0.75f, 0.15f },
				{ 0.06f, 1.00f, 0.22f },
				{ 0.022f, 1.00f, 0.60f },
			};

			int i = 0;
			for (const Layer& l : layers)
			{
				// const ImVec4 c = Mix(cyan, cyanHot, (float)i++ / 4.f);
				const ImU32 c = Utils::BlendRGBA(cyan, cyanHot, (float)i++ / 4.f);
				const float len = logoSize * HeadToTail + trailLen * l.lengthFrac;
				const float hh = logoSize * l.halfHeight;
				const ImU32 clear = Utils::BlendAlpha(c, 0.f, Utils::ABGR);
				const ImU32 peak = Utils::BlendAlpha(c, l.alpha * alpha, Utils::ABGR);
				dl->AddRectFilledMultiColor(ImVec2(hx - len, hy - hh), ImVec2(hx, hy + hh), clear, peak, peak, clear);
			}
		}
	}

	// the actual watermark we draw
	inline Band Draw(const std::string& filename, float t, std::string watermarkLabel,
		int w, int h, ImTextureID logo)
	{
		Band band;
		if (t < 0.f || t > Duration || w <= 0 || h <= 0) return band;

		ImDrawList* dl = ImGui::GetForegroundDrawList();
		ImFont* font = ImGui::GetFont();
		if (!dl || !font) return band;

		const bool hasLogo = logo != (ImTextureID)0;

		// everything scales with the output resolution (designed at 1080p)
		const float s = (float)h / 1080.f;
		const float W = (float)w;

		// ---- timeline ----
		const float openE = EaseOutExpo(Seg(t, 0.00f, 0.80f));      // band opens from a center line
		const float closeE = EaseInCubic(Seg(t, 3.80f, Duration));  // ...and collapses back into it
		const float bandE = openE * (1.f - closeE);
		const float textAlpha = Seg(t, 0.20f, 0.65f) * (1.f - Seg(t, 3.55f, 4.05f));
		const float lineE = EaseOutCubic(Seg(t, 0.10f, 1.00f)) * (1.f - EaseInCubic(Seg(t, 3.75f, 4.45f)));
		const float logoAlpha = Seg(t, 0.25f, 0.45f);
		const float flyIn = EaseOutCubic(Seg(t, 0.30f, 1.60f));     // comet streaks in from the left
		const float flyOut = EaseInCubic(Seg(t, 3.30f, 4.00f));     // ...and leaves to the right
		const float landPulse = std::sin(Seg(t, 1.40f, 2.40f) * PI);

		// ---- palette: surface + text follow the app theme, accents are Comet's cyan/white ----
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImU32 surface = CardBGCol; // theme headerBg
		const ImU32 themeText = CardTextCol;

		// cyan sampled from the app logo; darker on light themes so it stays readable
		const ImU32 cyan = Utils::PackRGBA(0.40f, 0.94f, 0.88f, 1.f, Utils::ABGR);
		const ImU32 cyanHot = Utils::BlendRGBA(cyan, IM_COL32_WHITE, 0.70f);
		const ImU32 nameCol = CardTextCol;

		const float labelSize = 19.f * s;
		const float nameSize = 44.f * s;
		const float pad = 42.f * s;
		const float lineGap = 8.f * s;

		const std::string name = Ellipsize(font, nameSize, filename.empty() ? "Untitled" : filename, W * 0.55f);
		const ImVec2 labelSz = font->CalcTextSizeA(labelSize, FLT_MAX, 0.f, watermarkLabel.c_str());
		const ImVec2 nameSz = font->CalcTextSizeA(nameSize, FLT_MAX, 0.f, name.c_str());

		const float blockH = labelSz.y + lineGap + nameSz.y;
		const float fullH = blockH + pad * 2.f;

		// ---- band: centered on both axes, full width ----
		const float bandH = std::round(fullH * bandE);
		if (bandH < 1.f) return band;
		const float cy = std::round((float)h * 0.5f);
		const float y0 = std::round(cy - bandH * 0.5f);
		const float y1 = y0 + bandH;
		const ImVec2 p0(0.f, y0), p1(W, y1);

		band.active = true;
		band.y0 = y0;
		band.y1 = y1;

		// ---- layout: [ label / name ] [gap] [ logo ], centered as one group ----
		const float logoSize = hasLogo ? blockH * 1.6f : 0.f;
		const float logoGap = hasLogo ? 28.f * s : 0.f;
		const float textW = std::max(labelSz.x, nameSz.x);
		const float groupW = textW + logoGap + logoSize;
		const float textX = std::round(W * 0.5f - groupW * 0.5f);
		const float restX = textX + textW + logoGap + logoSize * 0.5f; // logo center once landed
		const float startX = -logoSize;                                  // off the left edge
		const float exitX = W + logoSize * 1.5f;                         // off the right edge
		const float cometX = startX + (restX - startX) * flyIn + (exitX - restX) * flyOut;

		const float rc = std::cos(LogoRotation), rs = std::sin(LogoRotation);
		const ImVec2 head(cometX + (HeadU * rc - HeadV * rs) * logoSize,
			cy + (HeadU * rs + HeadV * rc) * logoSize);

		// everything is clipped to the band so nothing spills while it opens/closes
		dl->PushClipRect(p0, p1, true);

		// theme-colored scrim over the blurred scene (the blur itself is drawn by MIDIApp)
		// dl->AddRectFilled(p0, p1, Col(surface, lightTheme ? 0.42f : 0.50f));
		dl->AddRectFilled(p0, p1, Utils::BlendAlpha(surface, 0.50f, Utils::ABGR));

		// soft cyan glow hugging the top and bottom edges
		{
			const float glowH = std::min(bandH * 0.5f, 34.f * s);
			ImU32 glow = Utils::BlendAlpha(cyan, 0.13f * bandE, Utils::ABGR);
			ImU32 clear = Utils::BlendAlpha(cyan, 0.f, Utils::ABGR);
			dl->AddRectFilledMultiColor(ImVec2(0.f, y0), ImVec2(W, y0 + glowH), glow, glow, clear, clear);
			dl->AddRectFilledMultiColor(ImVec2(0.f, y1 - glowH), ImVec2(W, y1), clear, clear, glow, glow);
		}

		// hairlines on the top and bottom edges, growing out from the center (cyan -> white hot core)
		{
			const float thick = std::max(1.f, 1.5f * s);
			const float lw = W * lineE;
			if (lw > 1.f)
			{
				const float lx0 = W * 0.5f - lw * 0.5f, lxm = W * 0.5f, lx1 = lx0 + lw;
				const ImU32 edge = Utils::BlendAlpha(cyan, 0.f, Utils::ABGR);
				const ImU32 peak = Utils::BlendAlpha(cyanHot, 0.95f, Utils::ABGR);
				const float ys[2] = { y0, y1 - thick };
				for (float ly : ys)
				{
					dl->AddRectFilledMultiColor(ImVec2(lx0, ly), ImVec2(lxm, ly + thick), edge, peak, peak, edge);
					dl->AddRectFilledMultiColor(ImVec2(lxm, ly), ImVec2(lx1, ly + thick), peak, edge, edge, peak);
				}
			}
		}

		// comet trail: long while it's flying, gone by the time it lands
		if (hasLogo)
		{
			const float trailE = std::max(1.f - flyIn, flyOut);
			const float trailAlpha = Clamp01(trailE * 3.f) * logoAlpha;
			if (trailAlpha > 0.f)
				DrawTrail(dl, head.x, head.y, logoSize, 700.f * s * trailE, cyan, cyanHot, trailAlpha);
		}

		// text: the comet pulls the reveal edge along, so the name appears right behind it
		{
			const float revealRight = cometX - logoSize * 0.2f;
			const float blockTop = cy - blockH * 0.5f;
			DrawRevealedText(dl, font, labelSize, ImVec2(textX, blockTop), revealRight, watermarkLabel, cyan, textAlpha);
			DrawRevealedText(dl, font, nameSize, ImVec2(textX, blockTop + labelSz.y + lineGap), revealRight, name, nameCol, textAlpha);
		}

		// the logo itself: soft halo around the head (pulses on landing), then the rotated icon
		if (hasLogo && logoAlpha > 0.f)
		{
			const float haloA = 0.20f * (1.f + 2.f * landPulse) * logoAlpha;
			DrawGlow(dl, head, logoSize * 0.72f, cyanHot, haloA);

			const float hs = logoSize * 0.5f;
			auto corner = [&](float x, float y) { return ImVec2(cometX + x * rc - y * rs, cy + x * rs + y * rc); };
			dl->AddImageQuad(logo, corner(-hs, -hs), corner(hs, -hs), corner(hs, hs), corner(-hs, hs),
				ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1), Utils::BlendAlpha(IM_COL32_WHITE, logoAlpha, Utils::ABGR));
		}

		dl->PopClipRect();
		return band;
	}
}