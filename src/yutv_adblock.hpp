#pragma once

#include <string>
#include <algorithm>
#include <cctype>

namespace yutv {

// Built-in lightweight network & DOM AdBlock for YouTube, Twitch, VK Video, RuTube, and web players.
// Plus users can drop any full Chrome/Edge extension (uBlock Origin, SponsorBlock, 7TV, BTTV)
// into %LOCALAPPDATA%\YuTV\Extensions\ for full browser extension support!
class AdBlocker {
public:
    static bool ExtractHost(const std::string& lowerUrl, std::string& outHost) {
        size_t pos = 0;
        if (lowerUrl.rfind("https://", 0) == 0) pos = 8;
        else if (lowerUrl.rfind("http://", 0) == 0) pos = 7;
        else return false;

        size_t end = lowerUrl.find_first_of("/?#", pos);
        std::string auth = (end == std::string::npos) ? lowerUrl.substr(pos) : lowerUrl.substr(pos, end - pos);
        size_t at = auth.rfind('@');
        if (at != std::string::npos) auth = auth.substr(at + 1);
        size_t colon = auth.find(':');
        if (colon != std::string::npos) auth = auth.substr(0, colon);
        if (auth.empty()) return false;
        outHost = auth;
        return true;
    }

    static bool HostMatches(const std::string& host, const char* domain) {
        size_t dlen = strlen(domain);
        if (host.size() == dlen && host == domain) return true;
        if (host.size() > dlen && host[host.size() - dlen - 1] == '.' &&
            host.compare(host.size() - dlen, dlen, domain) == 0) {
            return true;
        }
        return false;
    }

    static bool ShouldBlockUrl(const std::wstring& wurl) {
        if (wurl.empty()) return false;
        std::string url;
        url.reserve(wurl.size());
        for (wchar_t c : wurl) {
            url.push_back(c < 128 ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '?');
        }

        // Never block local player server
        if (url.rfind("http://127.0.0.1:", 0) == 0) return false;

        static const char* kAdHosts[] = {
            "doubleclick.net",
            "googlesyndication.com",
            "googleadservices.com",
            "pagead2.googlesyndication.com",
            "adservice.google.com",
            "ad.mail.ru",
            "ads.vk.com",
            "target.my.com",
            "r.mail.ru",
            "rs.mail.ru",
            "top-fwz1.mail.ru",
            "an.yandex.ru",
            "mc.yandex.ru",
            "adfox.ru",
            "ads.adfox.ru",
            "yastatic.net/pcode/adfox",
            "amazon-adsystem.com",
            "adnxs.com",
            "taboola.com",
            "outbrain.com",
            "criteo.com",
            "scorecardresearch.com",
            "moatads.com",
            "imrworldwide.com",
            "imasdk.googleapis.com",
        };

        std::string host;
        if (ExtractHost(url, host)) {
            for (const char* dom : kAdHosts) {
                if (HostMatches(host, dom)) return true;
            }
        }

        static const char* kAdSubstrings[] = {
            "youtube.com/pagead/",
            "youtube.com/api/stats/ads",
            "youtube.com/ptracking",
            "youtube.com/get_midroll_info",
            "/al_video.php?act=ads_stat",
            "/al_audio.php?act=need_show_promo",
            "/ads_rotate.php",
            "/rbadman-html5",
            "mail.ru/k?",
            "/api/ads/",
        };

        for (const char* sub : kAdSubstrings) {
            if (url.find(sub) != std::string::npos) return true;
        }
        return false;
    }

    // Lightweight document-start script: hides banner ads & auto-skips video pre-rolls on YouTube/VK/RuTube
    static const wchar_t* PageAdSkipScript() {
        return LR"JS(
(() => {
  if (window.__yutv_adskip_installed) return;
  window.__yutv_adskip_installed = true;
  const css = `
    .ytp-ad-overlay-container, .ytp-ad-text-overlay, #player-ads, ytd-ad-slot-renderer,
    ytd-promoted-sparkles-web-renderer, ytd-display-ad-renderer, ytd-banner-promo-renderer,
    .video-ads .ytp-ad-module .ytp-ad-overlay-slot,
    [class*="ad-banner"], [id*="ad_banner"], .vk_ads_block {
      display: none !important;
    }
  `;
  const injectStyle = () => {
    if (!document.head || document.getElementById('__yutv_ad_css')) return;
    const s = document.createElement('style');
    s.id = '__yutv_ad_css';
    s.textContent = css;
    document.head.appendChild(s);
  };
  const tick = () => {
    injectStyle();
    // Auto-click YouTube / RuTube / VK skip-ad buttons
    const skipSels = [
      '.ytp-skip-ad-button',
      '.ytp-ad-skip-button',
      '.ytp-ad-skip-button-modern',
      '.ytp-ad-overlay-close-button',
      'button[class*="skip-ad"]',
      'button[class*="SkipButton"]'
    ];
    for (const sel of skipSels) {
      const btn = document.querySelector(sel);
      if (btn && btn.offsetParent !== null) {
        try { btn.click(); } catch (e) {}
      }
    }
    // Speed through unskippable YouTube video ads silently
    const player = document.querySelector('#movie_player');
    if (player && player.classList.contains('ad-showing')) {
      const v = player.querySelector('video');
      if (v) {
        v.muted = true;
        if (isFinite(v.duration) && v.duration > 0 && v.currentTime < v.duration - 0.1) {
          v.currentTime = v.duration;
        } else {
          v.playbackRate = 16;
        }
      }
    }
  };
  setInterval(tick, 400);
})();
)JS";
    }
};

} // namespace yutv
