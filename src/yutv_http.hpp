#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <algorithm>

#pragma comment(lib, "ws2_32.lib")

namespace yutv {

// Loopback-only HTTP/1.1 Range server (127.0.0.1) serving:
//  - /home   : customizable YuTV Home launcher with region-smart defaults, parsed site favicons,
//              Google / YouTube search, and persistent add/remove user shortcuts in localStorage
//  - /player : HTML5 full-frame local video player
//  - /media  : HTTP 206 Partial Content byte-range streaming for huge 4K .mp4/.mkv/.webm files
class LocalMediaServer {
public:
    ~LocalMediaServer() { Stop(); }

    bool Start() {
        if (running_.load()) return true;
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        wsaInit_ = true;

        listenSock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listenSock_ == INVALID_SOCKET) return false;

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;

        if (bind(listenSock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            closesocket(listenSock_);
            listenSock_ = INVALID_SOCKET;
            return false;
        }
        int len = sizeof(addr);
        getsockname(listenSock_, reinterpret_cast<sockaddr*>(&addr), &len);
        port_ = ntohs(addr.sin_port);

        if (listen(listenSock_, 8) != 0) {
            closesocket(listenSock_);
            listenSock_ = INVALID_SOCKET;
            return false;
        }

        running_.store(true);
        thread_ = std::thread([this]() { AcceptLoop(); });
        return true;
    }

    void Stop() {
        running_.store(false);
        if (listenSock_ != INVALID_SOCKET) {
            closesocket(listenSock_);
            listenSock_ = INVALID_SOCKET;
        }
        if (thread_.joinable()) thread_.join();
        if (wsaInit_) { WSACleanup(); wsaInit_ = false; }
    }

    std::wstring HomeUrl(bool ru) const {
        wchar_t url[128];
        swprintf_s(url, L"http://127.0.0.1:%u/home?lang=%s",
                   static_cast<unsigned>(port_), ru ? L"ru" : L"en");
        return url;
    }

    std::wstring SetFile(const std::wstring& path) {
        uint64_t ver = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            filePath_ = path;
            ver = ++fileVersion_;
        }
        wchar_t url[128];
        swprintf_s(url, L"http://127.0.0.1:%u/player?v=%llu",
                   static_cast<unsigned>(port_), static_cast<unsigned long long>(ver));
        return url;
    }

    uint16_t Port() const { return port_; }

private:
    static std::string MimeTypeForPath(const std::wstring& p) {
        size_t dot = p.find_last_of(L'.');
        if (dot == std::wstring::npos) return "video/mp4";
        std::wstring ext = p.substr(dot);
        for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
        if (ext == L".webm") return "video/webm";
        if (ext == L".mkv")  return "video/x-matroska";
        if (ext == L".mov")  return "video/quicktime";
        if (ext == L".ogg" || ext == L".ogv") return "video/ogg";
        if (ext == L".mp3")  return "audio/mpeg";
        return "video/mp4";
    }

    void AcceptLoop() {
        while (running_.load()) {
            SOCKET client = accept(listenSock_, nullptr, nullptr);
            if (client == INVALID_SOCKET) break;
            std::thread([this, client]() { HandleClient(client); }).detach();
        }
    }

    static void SendAll(SOCKET s, const char* data, size_t len) {
        size_t sent = 0;
        while (sent < len) {
            int n = send(s, data + sent, static_cast<int>(std::min<size_t>(len - sent, 65536)), 0);
            if (n <= 0) break;
            sent += static_cast<size_t>(n);
        }
    }

    static std::string BuildHomeHtml(bool ru) {
        std::string html = R"HTML(<!doctype html><html><head><meta charset="utf-8"><title>YuTV</title>
<style>
*{box-sizing:border-box;margin:0;padding:0;}
body{min-height:100vh;background:radial-gradient(circle at 18% 0%,#1f152c 0%,#0c0e15 55%,#07080d 100%);
color:#f2f4f8;font-family:'Segoe UI',system-ui,sans-serif;display:flex;flex-direction:column;
align-items:center;justify-content:center;padding:28px 24px;user-select:none;}
.brand{display:flex;align-items:center;gap:10px;margin-bottom:18px;}
.brand .yu{font-size:48px;font-weight:900;letter-spacing:-1.5px;color:#fff;}
.brand .tv{font-size:40px;font-weight:900;background:#ff184c;color:#fff;padding:1px 15px;border-radius:8px;letter-spacing:-0.5px;}
.sub{color:#8b92a6;font-size:14px;margin-bottom:22px;text-align:center;}
.search-wrap{width:100%;max-width:640px;margin-bottom:28px;}
.search{display:flex;gap:8px;background:#141722;border:1px solid #282e42;border-radius:12px;padding:6px;align-items:center;transition:border-color .15s;}
.search:focus-within{border-color:#ff184c;}
.eng{display:flex;background:#0d0f18;border-radius:8px;padding:3px;gap:2px;flex-shrink:0;}
.eng button{background:transparent;border:none;color:#8b92a6;font-size:12px;font-weight:700;padding:6px 10px;border-radius:6px;cursor:pointer;transition:all .14s;}
.eng button.on{background:#23283b;color:#fff;}
.search input{flex:1;background:transparent;border:none;padding:8px 10px;color:#fff;font-size:15px;outline:none;min-width:0;}
.search .go{background:#ff184c;border:none;border-radius:8px;padding:9px 18px;color:#fff;font-weight:700;font-size:14px;cursor:pointer;flex-shrink:0;}
.search .go:hover{background:#ff3563;}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(142px,1fr));gap:13px;width:100%;max-width:680px;}
.card{position:relative;background:#151824;border:1px solid #24293b;border-radius:14px;padding:18px 12px 15px;
text-decoration:none;color:#f2f4f8;display:flex;flex-direction:column;align-items:center;gap:10px;
transition:transform .14s,border-color .14s,background .14s;cursor:pointer;}
.card:hover{transform:translateY(-3px);border-color:#ff184c;background:#1c2032;}
.card .rm{position:absolute;top:7px;right:7px;width:22px;height:22px;border-radius:50%;border:none;
background:rgba(10,12,18,.78);color:#9aa2b8;font-size:14px;line-height:22px;text-align:center;
opacity:0;cursor:pointer;transition:opacity .12s,background .12s,color .12s;}
.card:hover .rm{opacity:1;}
.card .rm:hover{background:#ff184c;color:#fff;}
.ico{width:40px;height:40px;border-radius:10px;background:#1e2334;display:flex;align-items:center;justify-content:center;overflow:hidden;flex-shrink:0;}
.ico img{width:28px;height:28px;object-fit:contain;}
.ico .fb{font-size:18px;font-weight:800;color:#fff;display:none;}
.name{font-size:14px;font-weight:700;text-align:center;max-width:100%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;}
.host{font-size:11px;color:#6f778e;max-width:100%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;margin-top:-6px;}
.card.add{border-style:dashed;border-color:#343b52;background:rgba(21,24,36,.5);color:#9aa2b8;justify-content:center;}
.card.add:hover{border-color:#ff184c;color:#fff;background:#1a1e2e;}
.card.add .plus{font-size:28px;line-height:1;font-weight:300;}
.footer{margin-top:24px;display:flex;flex-direction:column;align-items:center;gap:10px;}
.hint{color:#6f778d;font-size:12px;text-align:center;line-height:1.7;}
.kbd{background:#1c2030;border:1px solid #2e354a;border-radius:5px;padding:1px 6px;color:#d6dce8;font-family:monospace;}
.reset{background:none;border:none;color:#66708a;font-size:12px;cursor:pointer;text-decoration:underline;}
.reset:hover{color:#cfd6e8;}
.modal-bg{position:fixed;inset:0;background:rgba(4,6,12,.76);display:none;align-items:center;justify-content:center;z-index:100;}
.modal-bg.open{display:flex;}
.modal{background:#161a26;border:1px solid #2c334a;border-radius:16px;padding:22px;width:92%;max-width:400px;display:flex;flex-direction:column;gap:12px;}
.modal h3{font-size:17px;font-weight:700;}
.modal label{font-size:12px;color:#9aa2b8;display:flex;flex-direction:column;gap:5px;}
.modal input{background:#0e1019;border:1px solid #2c334a;border-radius:9px;padding:10px 12px;color:#fff;font-size:14px;outline:none;}
.modal input:focus{border-color:#ff184c;}
.modal .row{display:flex;gap:8px;justify-content:flex-end;margin-top:6px;}
.modal .btn{border:none;border-radius:8px;padding:9px 16px;font-weight:700;font-size:13px;cursor:pointer;}
.modal .btn.cancel{background:#252a3d;color:#cfd6e8;}
.modal .btn.save{background:#ff184c;color:#fff;}
</style></head><body>
<div class="brand"><span class="yu">Yu</span><span class="tv">TV</span></div>
<div class="sub" id="sub"></div>
<div class="search-wrap"><form class="search" onsubmit="doSearch(event)">
<div class="eng"><button type="button" id="engG" class="on" onclick="setEng('google')">Google</button><button type="button" id="engY" onclick="setEng('youtube')">YouTube</button></div>
<input id="q" autocomplete="off"><button class="go" type="submit" id="btnGo"></button>
</form></div>
<div class="grid" id="grid"></div>
<div class="footer">
<div class="hint" id="hint"></div>
<button class="reset" id="btnReset" onclick="resetSites()"></button>
</div>
<div class="modal-bg" id="modalBg" onclick="if(event.target===this)closeModal()">
<form class="modal" onsubmit="saveSite(event)">
<h3 id="mTitle"></h3>
<label><span id="mUrlLbl"></span><input id="mUrl" placeholder="netflix.com" required></label>
<label><span id="mNameLbl"></span><input id="mName" placeholder="Netflix"></label>
<div class="row">
<button type="button" class="btn cancel" id="mCancel" onclick="closeModal()"></button>
<button type="submit" class="btn save" id="mSave"></button>
</div>
</form>
</div>
<script>
const RU = )HTML";

        html += (ru ? "true" : "false");
        html += R"HTML(;
const STORE_KEY = RU ? 'yutv_sites_v2_ru' : 'yutv_sites_v2_en';
const DEFAULTS = RU ? [
  {name:'Google',     url:'https://www.google.com'},
  {name:'YouTube',    url:'https://www.youtube.com'},
  {name:'Twitch',     url:'https://www.twitch.tv'},
  {name:'VK Видео',   url:'https://vkvideo.ru'},
  {name:'Кинопоиск',  url:'https://hd.kinopoisk.ru'},
  {name:'Kick',       url:'https://kick.com'}
] : [
  {name:'Google',      url:'https://www.google.com'},
  {name:'YouTube',     url:'https://www.youtube.com'},
  {name:'Twitch',      url:'https://www.twitch.tv'},
  {name:'Kick',        url:'https://kick.com'},
  {name:'Netflix',     url:'https://www.netflix.com'},
  {name:'Prime Video', url:'https://www.primevideo.com'}
];

let searchEng = localStorage.getItem('yutv_search_eng') || 'google';
function setEng(e){
  searchEng = e;
  localStorage.setItem('yutv_search_eng', e);
  document.getElementById('engG').classList.toggle('on', e==='google');
  document.getElementById('engY').classList.toggle('on', e==='youtube');
  document.getElementById('q').placeholder = e==='google'
    ? (RU ? 'Найти в Google (фильмы, сайты, видео) или вставить URL...' : 'Search Google (movies, sites, shows) or paste any URL...')
    : (RU ? 'Поиск на YouTube или вставить URL...' : 'Search YouTube or paste any URL...');
}

document.getElementById('sub').textContent = RU
  ? 'Гуглите фильмы, заходите на любые сайты или настройте свои закладки'
  : 'Search Google, open any streaming site, or customize your shortcuts';
document.getElementById('btnGo').textContent = RU ? 'Найти' : 'Go';
document.getElementById('btnReset').textContent = RU ? 'Сбросить сайты по умолчанию' : 'Reset default shortcuts';
document.getElementById('mTitle').textContent = RU ? 'Добавить сайт' : 'Add Shortcut';
document.getElementById('mUrlLbl').textContent = RU ? 'Адрес сайта (URL)' : 'Website URL';
document.getElementById('mNameLbl').textContent = RU ? 'Название (необязательно)' : 'Name (optional)';
document.getElementById('mCancel').textContent = RU ? 'Отмена' : 'Cancel';
document.getElementById('mSave').textContent = RU ? 'Добавить' : 'Add';
document.getElementById('hint').innerHTML = RU
  ? '<span class="kbd">F11</span> окно YuTV &nbsp;·&nbsp; <span class="kbd">F9</span> вкл/выкл ТВ &nbsp;·&nbsp; У ТВ: <span class="kbd">Tab</span>/<span class="kbd">Q</span> перемотка ±5с, <span class="kbd">F</span> пауза, <span class="kbd">V</span> меню &nbsp;·&nbsp; Локальные файлы и расширения — в <span class="kbd">☰</span>'
  : '<span class="kbd">F11</span> YuTV window &nbsp;·&nbsp; <span class="kbd">F9</span> toggle TV &nbsp;·&nbsp; At TV: <span class="kbd">Tab</span>/<span class="kbd">Q</span> seek ±5s, <span class="kbd">F</span> pause, <span class="kbd">V</span> menu &nbsp;·&nbsp; Local files & extensions in <span class="kbd">☰</span>';
setEng(searchEng);

function loadSites(){
  try {
    const raw = localStorage.getItem(STORE_KEY);
    if (raw) { const arr = JSON.parse(raw); if (Array.isArray(arr) && arr.length) return arr; }
  } catch {}
  return DEFAULTS.map(x => ({...x}));
}
function saveSites(arr){ localStorage.setItem(STORE_KEY, JSON.stringify(arr)); }

function hostOf(u){
  try { return new URL(u).hostname.replace(/^www\./,''); } catch { return u; }
}
function originOf(u){
  try { return new URL(u).origin; } catch { return u; }
}

function render(){
  const grid = document.getElementById('grid');
  grid.innerHTML = '';
  const sites = loadSites();
  sites.forEach((s, idx) => {
    const a = document.createElement('a');
    a.className = 'card';
    a.href = s.url;
    const host = hostOf(s.url);
    const origin = originOf(s.url);
    const fav1 = 'https://www.google.com/s2/favicons?sz=128&domain_url=' + encodeURIComponent(origin);
    const fav2 = origin + '/favicon.ico';

    const rm = document.createElement('button');
    rm.className = 'rm';
    rm.type = 'button';
    rm.textContent = '×';
    rm.title = RU ? 'Удалить' : 'Remove';
    rm.onclick = (ev) => { ev.preventDefault(); ev.stopPropagation(); removeSite(idx); };
    a.appendChild(rm);

    const ico = document.createElement('div');
    ico.className = 'ico';
    const img = document.createElement('img');
    const fb = document.createElement('span');
    fb.className = 'fb';
    fb.textContent = (s.name || host || '?')[0].toUpperCase();
    img.src = fav1;
    img.dataset.step = '1';
    img.onerror = () => {
      if (img.dataset.step === '1') { img.dataset.step = '2'; img.src = fav2; }
      else { img.style.display = 'none'; fb.style.display = 'block'; }
    };
    ico.appendChild(img);
    ico.appendChild(fb);
    a.appendChild(ico);

    const nm = document.createElement('div');
    nm.className = 'name';
    nm.textContent = s.name || host;
    a.appendChild(nm);

    const hs = document.createElement('div');
    hs.className = 'host';
    hs.textContent = host;
    a.appendChild(hs);
    grid.appendChild(a);
  });

  const add = document.createElement('button');
  add.type = 'button';
  add.className = 'card add';
  add.innerHTML = '<div class="plus">+</div><div class="name">' + (RU ? 'Добавить сайт' : 'Add site') + '</div>';
  add.onclick = openModal;
  grid.appendChild(add);
}

function removeSite(idx){
  const sites = loadSites();
  sites.splice(idx, 1);
  saveSites(sites);
  render();
}
function resetSites(){
  localStorage.removeItem(STORE_KEY);
  render();
}
function openModal(){
  document.getElementById('mUrl').value = '';
  document.getElementById('mName').value = '';
  document.getElementById('modalBg').classList.add('open');
  setTimeout(() => document.getElementById('mUrl').focus(), 20);
}
function closeModal(){
  document.getElementById('modalBg').classList.remove('open');
}
function saveSite(e){
  e.preventDefault();
  let u = document.getElementById('mUrl').value.trim();
  let n = document.getElementById('mName').value.trim();
  if (!u) return;
  if (!/^https?:\/\//i.test(u)) u = 'https://' + u;
  if (!n) {
    const h = hostOf(u).split('.')[0] || u;
    n = h.charAt(0).toUpperCase() + h.slice(1);
  }
  const sites = loadSites();
  sites.push({name: n, url: u});
  saveSites(sites);
  closeModal();
  render();
}
function doSearch(e){
  e.preventDefault();
  const v = document.getElementById('q').value.trim();
  if (!v) return;
  if (/^https?:\/\//i.test(v)) location.href = v;
  else if (v.includes('.') && !v.includes(' ')) location.href = 'https://' + v;
  else if (searchEng === 'youtube') location.href = 'https://www.youtube.com/results?search_query=' + encodeURIComponent(v);
  else location.href = 'https://www.google.com/search?q=' + encodeURIComponent(v);
}
render();
</script></body></html>)HTML";
        return html;
    }

    void HandleClient(SOCKET client) {
        DWORD timeoutMs = 5000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

        char reqBuf[4096];
        int recvd = recv(client, reqBuf, sizeof(reqBuf) - 1, 0);
        if (recvd <= 0) { closesocket(client); return; }
        reqBuf[recvd] = '\0';
        std::string req(reqBuf, recvd);

        if (req.rfind("GET /home", 0) == 0) {
            bool ru = (req.find("lang=en") == std::string::npos);
            std::string body = BuildHomeHtml(ru);
            char hdr[256];
            snprintf(hdr, sizeof(hdr),
                "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                "Content-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", body.size());
            SendAll(client, hdr, strlen(hdr));
            SendAll(client, body.data(), body.size());
            closesocket(client);
            return;
        }

        if (req.rfind("GET /player", 0) == 0) {
            uint64_t ver = 0;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                ver = fileVersion_;
            }
            char body[1024];
            snprintf(body, sizeof(body),
                "<!doctype html><html><head><meta charset='utf-8'><title>YuTV Player</title>"
                "<style>html,body{margin:0;padding:0;width:100%%;height:100%%;background:#000;overflow:hidden;}"
                "video{width:100vw;height:100vh;object-fit:contain;background:#000;}</style></head>"
                "<body><video id='v' src='/media?v=%llu' controls autoplay playsinline></video>"
                "<script>const v=document.getElementById('v');v.play().catch(()=>{});</script>"
                "</body></html>", static_cast<unsigned long long>(ver));
            std::string b(body);
            char hdr[256];
            snprintf(hdr, sizeof(hdr),
                "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                "Content-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", b.size());
            SendAll(client, hdr, strlen(hdr));
            SendAll(client, b.data(), b.size());
            closesocket(client);
            return;
        }

        if (req.rfind("GET /media", 0) == 0) {
            std::wstring path;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                path = filePath_;
            }
            HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hFile == INVALID_HANDLE_VALUE) {
                const char* nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                SendAll(client, nf, strlen(nf));
                closesocket(client);
                return;
            }
            LARGE_INTEGER fileSize{};
            GetFileSizeEx(hFile, &fileSize);
            int64_t total = fileSize.QuadPart;
            int64_t start = 0;
            int64_t end = total > 0 ? total - 1 : 0;
            bool isPartial = false;

            size_t rPos = req.find("Range: bytes=");
            if (rPos == std::string::npos) rPos = req.find("range: bytes=");
            if (rPos != std::string::npos && total > 0) {
                isPartial = true;
                const char* p = req.c_str() + rPos + 13;
                char* dash = nullptr;
                start = _strtoi64(p, &dash, 10);
                if (dash && *dash == '-' && dash[1] >= '0' && dash[1] <= '9') {
                    end = _strtoi64(dash + 1, nullptr, 10);
                }
                if (start < 0) start = 0;
                if (end >= total) end = total - 1;
                if (end < start) end = start;
            }

            int64_t contentLen = (total > 0) ? (end - start + 1) : 0;
            std::string mime = MimeTypeForPath(path);
            char hdr[512];
            if (isPartial) {
                snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 206 Partial Content\r\nContent-Type: %s\r\n"
                    "Accept-Ranges: bytes\r\nContent-Range: bytes %lld-%lld/%lld\r\n"
                    "Content-Length: %lld\r\nConnection: close\r\n\r\n",
                    mime.c_str(),
                    static_cast<long long>(start), static_cast<long long>(end),
                    static_cast<long long>(total), static_cast<long long>(contentLen));
            } else {
                snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n"
                    "Accept-Ranges: bytes\r\nContent-Length: %lld\r\nConnection: close\r\n\r\n",
                    mime.c_str(), static_cast<long long>(contentLen));
            }
            SendAll(client, hdr, strlen(hdr));

            LARGE_INTEGER seekPos{};
            seekPos.QuadPart = start;
            SetFilePointerEx(hFile, seekPos, nullptr, FILE_BEGIN);

            std::vector<char> chunk(65536);
            int64_t remain = contentLen;
            while (remain > 0 && running_.load()) {
                DWORD want = static_cast<DWORD>(std::min<int64_t>(remain, chunk.size()));
                DWORD got = 0;
                if (!ReadFile(hFile, chunk.data(), want, &got, nullptr) || got == 0) break;
                int sentTotal = 0;
                while (sentTotal < static_cast<int>(got)) {
                    int n = send(client, chunk.data() + sentTotal, static_cast<int>(got) - sentTotal, 0);
                    if (n <= 0) { remain = 0; break; }
                    sentTotal += n;
                }
                remain -= got;
            }
            CloseHandle(hFile);
            closesocket(client);
            return;
        }

        const char* nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        SendAll(client, nf, strlen(nf));
        closesocket(client);
    }

    SOCKET listenSock_ = INVALID_SOCKET;
    uint16_t port_ = 0;
    bool wsaInit_ = false;
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::mutex mtx_;
    std::wstring filePath_;
    uint64_t fileVersion_ = 0;
};

} // namespace yutv
