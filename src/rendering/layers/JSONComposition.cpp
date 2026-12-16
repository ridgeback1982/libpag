/////////////////////////////////////////////////////////////////////////////////////////////////
//
//  Tencent is pleased to support the open source community by making libpag available.
//
//  Copyright (C) 2021 THL A29 Limited, a Tencent company. All rights reserved.
//
//  Licensed under the Apache License, Version 2.0 (the "License"); you may not use this file
//  except in compliance with the License. You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
//  unless required by applicable law or agreed to in writing, software distributed under the
//  license is distributed on an "as is" basis, without warranties or conditions of any kind,
//  either express or implied. see the license for the specific language governing permissions
//  and limitations under the license.
//
/////////////////////////////////////////////////////////////////////////////////////////////////

#include <assert.h>
#include "base/utils/TimeUtil.h"
#include "base/utils/UniqueID.h"
#include "base/keyframes/SingleEaseKeyframe.h"
#include "pag/file.h"
#include "pag/pag.h"
#include "rendering/utils/LockGuard.h"
#include "rendering/utils/ScopedLock.h"
#include <fstream>
#include <sstream>
#include <curl/curl.h>
#include "codec/tags/VideoSequence.h"
#include "rendering/utils/media/FFAudioReader.h"
#include "rendering/utils/media/FFAudioMixer.h"
#include "rendering/utils/media/FFImageReader.h"
#include "rendering/utils/media/FFFormatUtil.h"
#include "rendering/graphics/Glyph.h"
#include "rendering/graphics/Modifier.h"
#include "rendering/graphics/Recorder.h"
#include "rendering/renderers/TextRenderer.h"
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char** environ;

//ffmpeg
extern "C" {
  #include "libavcodec/avcodec.h"
  #include "libavformat/avformat.h"
  #include "libavutil/avutil.h"
  #include "libavutil/channel_layout.h"
  #include "libavutil/audio_fifo.h"
  #include "libswscale/swscale.h"
  #include "libavutil/imgutils.h"
}
#include "MovieObject.h"
#include "utils/file_util.h"
#include "utils/common_util.h"
#include "nas_config.h"
#include "utils/auth_http_headers.h"
#include <set>
#include <cmath>
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <regex>
#include <filesystem>
#include <string>
#include <locale>
#include <codecvt>
#include <algorithm>
#include <utility>
#include <random>
#include <thread>
#include <utility>


#if defined(__linux__)
#include <sys/stat.h>
#include <sys/types.h>
#include "rendering/utils/media/CVImageTool.h"
#elif defined(__APPLE__) && defined(__MACH__)
#include <sys/stat.h>
#include <sys/types.h>
#include "rendering/utils/media/CVImageTool.h"
#endif

namespace fs = std::filesystem;

//NOTE:
//zzy, work alone

namespace movie {

size_t CurlWriteCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    std::ofstream* out = static_cast<std::ofstream*>(userp);
    size_t totalSize = size * nmemb;
    out->write(static_cast<char*>(contents), totalSize);
    return totalSize;
}

int curlDownloadOnceInternal(CURL* curl, const std::string& url, const std::string& localPath,
                            const std::string& userpwd, bool useFullMode,
                            long& out_http_code, CURLcode& out_res, std::string& out_errmsg) {
    std::ofstream file(localPath, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        out_errmsg = "Failed to open local file for writing: " + localPath;
        return -1;
    }

    curl_easy_reset(curl);

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERPWD, userpwd.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, CurlWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &file);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 300000L);    //5 min
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 30000L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPIDLE, 30L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPINTVL, 10L);
    curl_easy_setopt(curl, CURLOPT_EXPECT_100_TIMEOUT_MS, 500L);

    struct curl_slist* headers = NULL;
    if (useFullMode) {
        headers = pag::auth_headers::buildFullHttpHeadersCurl(url);
        static std::string cookieStr = pag::auth_headers::getFullCookieString();
        curl_easy_setopt(curl, CURLOPT_COOKIE, cookieStr.c_str());
    } else {
        headers = pag::auth_headers::buildLightHttpHeadersCurl();
        curl_easy_setopt(curl, CURLOPT_COOKIE, "");
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    out_res = curl_easy_perform(curl);

    file.flush();
    file.close();

    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    out_http_code = http_code;

    if (out_res != CURLE_OK) {
        out_errmsg = curl_easy_strerror(out_res);
    }

    curl_slist_free_all(headers);

    if (out_res == CURLE_OK && (http_code == 200 || http_code == 206)) {
        return 0;
    }
    return -1;
}

int curlDownloadOnce(CURL* curl, const std::string& url, const std::string& localPath,
                     const std::string& userpwd, long& out_http_code,
                     CURLcode& out_res, std::string& out_errmsg) {
    int rc = curlDownloadOnceInternal(curl, url, localPath, userpwd, false, out_http_code, out_res, out_errmsg);

    if (rc != 0 && out_http_code == 403) {
        std::cerr << "curlDownloadOnce Light mode got 403, retry with full headers + cookies ..." << std::endl;
        rc = curlDownloadOnceInternal(curl, url, localPath, userpwd, true, out_http_code, out_res, out_errmsg);
    }

    return rc;
}

int curlDownload(const std::string& url, const std::string& localPath, bool justOnce = false) {
    if (fs::exists(localPath) && fs::file_size(localPath) > 0) {
        std::cout << "curlDownload, localPath already exists: " << localPath << std::endl;
        return 0;
    }

    std::string userpwd = std::string(NAS_USERNAME) + ":" + NAS_PASSWORD;

    curl_global_init(CURL_GLOBAL_DEFAULT);
    CURL* curl = curl_easy_init();
    if (!curl) {
        std::cerr << "curl_easy_init failed" << std::endl;
        return -1;
    }

    int ret = -1;
    const int maxTries = justOnce ? 1 : 3;
    long last_http_code = 0;
    CURLcode last_res = CURLE_OK;
    std::string last_err;

    for (int attempt = 1; attempt <= maxTries; attempt++) {
        long http_code = 0;
        CURLcode res = CURLE_OK;
        std::string errmsg;

        int rc = curlDownloadOnce(curl, url, localPath, userpwd, http_code, res, errmsg);

        last_http_code = http_code;
        last_res = res;
        last_err = errmsg;

        if (rc == 0) {
            ret = 0;
            break;
        }

        if (res != CURLE_OK) {
            std::cerr << "curlDownload attempt " << attempt << "/" << maxTries
                      << " curl_easy_perform failed (" << res << "): " << errmsg << std::endl;
        } else if (http_code != 200) {
            std::cerr << "curlDownload attempt " << attempt << "/" << maxTries
                      << " HTTP error: " << http_code << std::endl;
        }

        if (attempt >= maxTries) {
            fs::remove(localPath);
            break;
        }

        int backoff_ms = (attempt == 1) ? 200 : (attempt == 2 ? 1000 : 5000);
        std::cerr << "  retry after " << backoff_ms << "ms ..." << std::endl;
        std::this_thread::sleep_for(std::chrono::milliseconds(backoff_ms));
    }

    curl_easy_cleanup(curl);

    if (ret != 0) {
        fs::remove(localPath);
        if (last_res != CURLE_OK) {
            std::cerr << "curlDownload finally failed: curl error (" << last_res
                      << ") " << last_err << std::endl;
        } else {
            std::cerr << "curlDownload finally failed: HTTP code " << last_http_code << std::endl;
        }
    }

    return ret;
}

int pickCenterColorFromImage(const std::string& image_path, uint8_t* r, uint8_t* g, uint8_t* b) {
  pag::FFImageReader imgReeader(image_path);
  int width = imgReeader.width();
  int height = imgReeader.height();
  if (width <= 0 || height <= 0) {
    return -1;
  }
  float offsetRatio = 0.1f;
  int samples[][2] = {
      {(int)std::round(width * offsetRatio * 4),             (int)std::round(height * offsetRatio * 4)},
      {width - (int)std::round(width * offsetRatio * 4),     (int)std::round(height * offsetRatio * 4)},
      {(int)std::round(width * offsetRatio * 4),             height - (int)std::round(height * offsetRatio * 4)},
      {width - (int)std::round(width * offsetRatio * 4),     height - (int)std::round(height * offsetRatio * 4)},

      {(int)std::round(width * offsetRatio * 4.5),             (int)std::round(height * offsetRatio * 4.5)},
      {width - (int)std::round(width * offsetRatio * 4.5),     (int)std::round(height * offsetRatio * 4.5)},
      {(int)std::round(width * offsetRatio * 4.5),             height - (int)std::round(height * offsetRatio * 4.5)},
      {width - (int)std::round(width * offsetRatio * 4.5),     height - (int)std::round(height * offsetRatio * 4.5)}
  };
  int rows = sizeof(samples) / sizeof(samples[0]);
  int tr = 0, tg = 0, tb = 0;
  for (int row = 0; row < rows; row++) {
      int x = samples[row][0];
      int y = samples[row][1];
      uint8_t r, g, b;
      if (imgReeader.getColor(x, y, &r, &g, &b) < 0) {
          std::cerr << "Failed to get color at (" << x << ", " << y << ")" << std::endl;
          tr = 0;
          tg = 0;
          tb = 0;
          break;
      }
      tr += r;
      tg += g;
      tb += b;
  }
  *r = tr / rows;
  *g = tg / rows;
  *b = tb / rows;
  return 0;
}

int pickColorFromImage(const std::string& image_path, uint8_t* r, uint8_t* g, uint8_t* b) {
    pag::FFImageReader imgReeader(image_path);
    int width = imgReeader.width();
    int height = imgReeader.height();
    if (width <= 0 || height <= 0) {
      return -1;
    }
    float offsetRatio = 0.1f;
    int samples[][2] = {
        {(int)std::round(width * offsetRatio),             (int)std::round(height * offsetRatio)},
        {width - (int)std::round(width * offsetRatio),     (int)std::round(height * offsetRatio)},
        {(int)std::round(width * offsetRatio),             height - (int)std::round(height * offsetRatio)},
        {width - (int)std::round(width * offsetRatio),     height - (int)std::round(height * offsetRatio)},

        {(int)std::round(width * offsetRatio * 2),             (int)std::round(height * offsetRatio * 2)},
        {width - (int)std::round(width * offsetRatio * 2),     (int)std::round(height * offsetRatio * 2)},
        {(int)std::round(width * offsetRatio * 2),             height - (int)std::round(height * offsetRatio * 2)},
        {width - (int)std::round(width * offsetRatio * 2),     height - (int)std::round(height * offsetRatio * 2)},
        
        {(int)std::round(width * offsetRatio * 3),             (int)std::round(height * offsetRatio * 3)},
        {width - (int)std::round(width * offsetRatio * 3),     (int)std::round(height * offsetRatio * 3)},
        {(int)std::round(width * offsetRatio * 3),             height - (int)std::round(height * offsetRatio * 3)},
        {width - (int)std::round(width * offsetRatio * 3),     height - (int)std::round(height * offsetRatio * 3)},
        
        {(int)std::round(width * offsetRatio * 4),             (int)std::round(height * offsetRatio * 4)},
        {width - (int)std::round(width * offsetRatio * 4),     (int)std::round(height * offsetRatio * 4)},
        {(int)std::round(width * offsetRatio * 4),             height - (int)std::round(height * offsetRatio * 4)},
        {width - (int)std::round(width * offsetRatio * 4),     height - (int)std::round(height * offsetRatio * 4)}
    };
    int rows = sizeof(samples) / sizeof(samples[0]);
    int tr = 0, tg = 0, tb = 0;
    for (int row = 0; row < rows; row++) {
        int x = samples[row][0];
        int y = samples[row][1];
        uint8_t r, g, b;
        if (imgReeader.getColor(x, y, &r, &g, &b) < 0) {
            std::cerr << "Failed to get color at (" << x << ", " << y << ")" << std::endl;
            tr = 0;
            tg = 0;
            tb = 0;
            break;
        }
        tr += r;
        tg += g;
        tb += b;
    }
    *r = tr / rows;
    *g = tg / rows;
    *b = tb / rows;
    return 0;
}

int VideoContent::init(const std::string& tmpDir) {
  bool remote = pag::starts_with(path, "http://") || pag::starts_with(path, "https://");
  // printf("VideoContent::init, remote:%d\n", remote);
  if (remote) {
      //create local path
      _localPath = tmpDir + "/" + pag::getFileNameFromUrl(path);
      //download to local path
      printf("VideoContent::init, will download %s\n", path.c_str());
      auto tick1 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
      if (curlDownload(path, _localPath) < 0) {
          printf("VideoContent::init, download failed\n");
          return -1;
      }
      auto tick2 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
      printf("VideoContent::init, download done, cost: %d ms, file size: %lld KB\n", (int)(tick2-tick1).count(), (long long)fs::file_size(_localPath)/1024);
  } else {
    _localPath = path;
  }

  if (_width == 0 || _height == 0 || _fps == 0) {
    pag::FFFormatUtil vutil(_localPath);
    _width = vutil.width();
    _height = vutil.height();
    _fps = vutil.fps();
    _duration = vutil.durationMS();
  }
  
  return 0;
}

int AudioContent::init(const std::string& tmpDir) {
  bool remote = pag::starts_with(path, "http://") || pag::starts_with(path, "https://");
  // printf("AudioContent::init, remote:%d\n", remote);
  if (remote) {
      //create local path
      _localPath = tmpDir + "/" + pag::getFileNameFromUrl(path);
      //download to local path
      printf("AudioContent::init, will download %s\n", path.c_str());
      auto tick1 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
      if (curlDownload(path, _localPath) < 0) {
          printf("AudioContent::init, download failed\n");
          return -1;
      }
      auto tick2 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
      printf("AudioContent::init, download done, cost: %d ms, file size: %lld KB\n", (int)(tick2-tick1).count(), (long long)fs::file_size(_localPath)/1024);
  } else {
    _localPath = path;
  }
  return 0;
}

int ImageContent::init(const std::string& tmpDir) {
  bool remote = pag::starts_with(path, "http://") || pag::starts_with(path, "https://");
  // printf("VideoContent::init, remote:%d\n", remote);
  if (remote) {
      //create local path
      _localPath = tmpDir + "/" + pag::getFileNameFromUrl(path);
      //download to local path
      printf("ImageContent::init, will download %s\n", path.c_str());
      auto tick1 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
      if (curlDownload(path, _localPath) < 0) {
          printf("ImageContent::init, download failed\n");
          return -1;
      }
      auto tick2 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
      printf("ImageContent::init, download done, cost: %d ms, file size: %lld KB\n", (int)(tick2-tick1).count(), (long long)fs::file_size(_localPath)/1024);
  } else {
    _localPath = path;
  }

  if (_width == 0 || _height == 0) {
    pag::FFFormatUtil vutil(_localPath);
    _width = vutil.width();
    _height = vutil.height();
  }
  return 0;
}

int UnderlinedTextContent::init([[maybe_unused]]const std::string& tmpDir) {
  
  
  return 0;
}

struct RGB {
    double r; // 0-255
    double g; // 0-255
    double b; // 0-255
};

struct RGBA {
    uint8_t r; // 0-255
    uint8_t g; // 0-255
    uint8_t b; // 0-255 
    uint8_t a; // 0-255
};

struct HSV {
    double h; // 0-360 (色相)
    double s; // 0-1   (饱和度)
    double v; // 0-1   (明度)
};

// RGB 转 HSV
static HSV rgbToHsv(const RGB& rgb) {
    double r = rgb.r / 255.0;
    double g = rgb.g / 255.0;
    double b = rgb.b / 255.0;

    double maxVal = std::max({r, g, b});
    double minVal = std::min({r, g, b});
    double delta = maxVal - minVal;

    HSV hsv;
    hsv.v = maxVal;

    // 计算饱和度
    hsv.s = (maxVal == 0) ? 0 : (delta / maxVal);

    // 计算色相
    if (delta == 0) {
        hsv.h = 0; // 灰色（无色相）
    } else {
        if (maxVal == r) {
            hsv.h = 60 * fmod(((g - b) / delta), 6);
        } else if (maxVal == g) {
            hsv.h = 60 * (((b - r) / delta) + 2);
        } else if (maxVal == b) {
            hsv.h = 60 * (((r - g) / delta) + 4);
        }

        if (hsv.h < 0) {
            hsv.h += 360; // 确保色相为正
        }
    }

    return hsv;
}

static bool isReddish(float h, float s, [[maybe_unused]]float v, float satThresh = 0.5f) {
  if (s < satThresh) {
      // 饱和度太低，不算偏红
      return false;
  }
  //比较严格的红色：仅保留色相接近 0/360 度的纯红，排除橙、黄、粉、紫等近似色
  //https://zh.rakko.tools/tools/30/
  return (h >= 0 && h <= 20) || (h >= 340 && h <= 360);
}

// HSV 转 RGB
static RGB hsvToRgb(const HSV& hsv) {
    double h = hsv.h;
    double s = hsv.s;
    double v = hsv.v;

    double c = v * s; // 色调的强度
    double x = c * (1 - fabs(fmod(h / 60.0, 2) - 1));
    double m = v - c;

    double r = 0, g = 0, b = 0;

    if (h >= 0 && h < 60) {
        r = c; g = x; b = 0;
    } else if (h >= 60 && h < 120) {
        r = x; g = c; b = 0;
    } else if (h >= 120 && h < 180) {
        r = 0; g = c; b = x;
    } else if (h >= 180 && h < 240) {
        r = 0; g = x; b = c;
    } else if (h >= 240 && h < 300) {
        r = x; g = 0; b = c;
    } else if (h >= 300 && h < 360) {
        r = c; g = 0; b = x;
    }

    // 调整到 [0, 255] 范围
    RGB rgb;
    rgb.r = (r + m) * 255;
    rgb.g = (g + m) * 255;
    rgb.b = (b + m) * 255;

    return rgb;
}

// 分析背景图颜色，返回推荐的文字颜色：暗背景用白字，亮背景用黑字
// 逻辑参考 ArticleContent::init 中的取色逻辑
// url 为远端地址时，会先下载到临时目录再分析
PAG_API int analyzeTextColor(const std::string& url, std::string& textColor, std::string& backgroundColor) {
  textColor = "rgb(255,255,255)";    //默认白字
  backgroundColor = "rgba(255,255,255,0.8)";    //默认半透明白色背景
  if (url.empty()) {
    return 0;
  }

  //远端图片先下载到本地
  bool remote = pag::starts_with(url, "http://") || pag::starts_with(url, "https://");
  std::string localPath = url;
  fs::path tmpDir;
  if (remote) {
    tmpDir = pag::create_temp_directory("analyze_color_");
    localPath = (tmpDir / pag::getFileNameFromUrl(url)).string();
    printf("analyzeTextColor, will download %s\n", url.c_str());
    if (curlDownload(url, localPath) < 0) {
      printf("analyzeTextColor, download failed, use default text color:%s\n", textColor.c_str());
      fs::remove_all(tmpDir);
      return 0;
    }
  }

  uint8_t r, g, b;
  if (pickCenterColorFromImage(localPath, &r, &g, &b) == 0) {
    RGB rgb = {(double)r, (double)g, (double)b};
    HSV hsv = rgbToHsv(rgb);
    if (hsv.v < 0.42) {
      textColor = "rgba(255,255,255,1.0)";    //dark image, use white font color
      backgroundColor = "rgba(0,0,0,0.7)";  //use semi-transparent black background
    } else {
      textColor = "rgba(0,0,0,1.0)";          //light image, use black font color
      backgroundColor = "rgba(255,255,255,0.8)";  //use semi-transparent white background
    }
  } else {
    printf("analyzeTextColor, pick center color failed, use default text color:%s\n", textColor.c_str());
  }

  if (remote) {
    fs::remove_all(tmpDir);   //分析结束，清理下载的临时文件
  }
  return 1;
}

int ArticleContent::init(const std::string& tmpDir) {
  std::string bgcLocalPath;
  if (!_bgcImageUrl.empty()) {
    bgcLocalPath = _bgcImageUrl;
    bool remote = pag::starts_with(_bgcImageUrl, "http://") || pag::starts_with(_bgcImageUrl, "https://");
    if (remote) {
        //create local path
        bgcLocalPath = tmpDir + "/" + pag::getFileNameFromUrl(_bgcImageUrl);
        
        //download to local path
        printf("ArticleContent::init, will download %s\n", _bgcImageUrl.c_str());
        auto tick1 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
        if (curlDownload(_bgcImageUrl, bgcLocalPath) < 0) {
            printf("ArticleContent::init, download failed\n");
            return -1;
        }
        auto tick2 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
        printf("ArticleContent::init, download done, cost: %d ms\n", (int)(tick2-tick1).count());
    }
  }

  if (!bgcLocalPath.empty()) {
    if (backgroundColor == "auto") {
      uint8_t r, g, b;
      float alpha = 0.4;
      if (pickColorFromImage(bgcLocalPath, &r, &g, &b) == 0) {
        RGB rgb = {(double)r, (double)g, (double)b};
        // https://www.jyshare.com/front-end/868/   在线调整颜色
        HSV hsv = rgbToHsv(rgb);    //色相不变
        hsv.s = 0.05;               //低饱和度
        hsv.v = 0.95;               //高亮度，向白色靠近
        RGB newRGB = hsvToRgb(hsv);
        r = (uint8_t)newRGB.r;
        g = (uint8_t)newRGB.g; 
        b = (uint8_t)newRGB.b;
        std::stringstream ss;
        ss << "rgba(" << (int)r << "," << (int)g << "," << int(b) << "," << alpha << ")";
        backgroundColor = ss.str();
        printf("ArticleContent::init, pick bgc:%s\n", backgroundColor.c_str());
      }
    } else {
  #if defined(__linux__) || defined(__APPLE__) && defined(__MACH__)
      printf("ArticleContent::init, check if bgi has rect frame\n");
      // ai_bgi_ 前缀的背景图由 AI 生成，跳过边框检测
      std::string bgcFileName = fs::path(bgcLocalPath).filename().string();
      if (pag::starts_with(bgcFileName, "ai_bgi")) {
        printf("ArticleContent::init, skip rect frame check for ai bgi:%s\n", bgcFileName.c_str());
      } else if (pag::CVImageTool::hasApproxRectFrameInside(bgcLocalPath)) {
        //if there is a rectangle frame(边框) in the bgi, bgc will be useless
        //so hard code it to totally transparent(any color)
        backgroundColor = "rgba(255,255,255,0.0)";
        printf("ArticleContent::init, make bgc totally transparent\n");
      }
  #endif
      if (textColor == "auto") {
        uint8_t r, g, b;
        if (pickCenterColorFromImage(bgcLocalPath, &r, &g, &b) == 0) {
          RGB rgb = {(double)r, (double)g, (double)b};
          // https://www.jyshare.com/front-end/868/   在线调整颜色
          HSV hsv = rgbToHsv(rgb);    //色相不变
          if (hsv.v < 0.42) {
            //dark image
            textColor = "rgba(255,255,255,1.0)";    //use white font color
            backgroundColor = "rgba(0,0,0,0.7)";  //set bgc to transparent
          } else {
            //just set red font color as highlight, so if bgi is red, avoid highlight
            if (isReddish(hsv.h, hsv.s, hsv.v)) {
              enableHighLight = false;
            }
            textColor = "rgba(0,0,0,1.0)";          //use black font color
          }
          printf("ArticleContent::init, pick text color:%s\n", textColor.c_str());
        }
      }
    }
  }
  //final protection
  if (backgroundColor == "auto") {
    backgroundColor = "rgba(255,255,255,0.7)";
    printf("ArticleContent::init, bgc final protection\n");
  }
  
  return 0;
}

//zzy, 探测源素材的容器层特征：顶层 major brand（ftyp）以及 moov/mdat 的先后顺序。
//只顺序扫描顶层 box 的头部，不解析 moov 内部，开销极小。返回 0 表示探测成功。
static int probeSourceMux(const std::string& path, std::string& majorBrand, int& moovBeforeMdat) {
  std::ifstream f(path, std::ios::binary);
  if (!f.is_open()) {
    return -1;
  }
  f.seekg(0, std::ios::end);
  uint64_t fileSize = (uint64_t)f.tellg();
  majorBrand.clear();
  moovBeforeMdat = -1;   //-1 未知, 0 moov 在 mdat 之后, 1 moov 在 mdat 之前
  bool mdatSeen = false;
  uint64_t offset = 0;
  while (offset + 8 <= fileSize) {
    f.seekg((std::streamoff)offset, std::ios::beg);
    unsigned char hdr[16] = {0};
    f.read((char*)hdr, 8);
    if (f.gcount() != 8) {
      break;
    }
    uint64_t size = ((uint64_t)hdr[0] << 24) | ((uint64_t)hdr[1] << 16) | ((uint64_t)hdr[2] << 8) | hdr[3];
    std::string type((char*)hdr + 4, 4);
    uint64_t headerSize = 8;
    if (size == 1) {
      //64 位扩展长度
      f.read((char*)hdr + 8, 8);
      if (f.gcount() != 8) {
        break;
      }
      size = 0;
      for (int i = 0; i < 8; i++) {
        size = (size << 8) | hdr[8 + i];
      }
      headerSize = 16;
    } else if (size == 0) {
      //延续到文件末尾（通常是最后一个 mdat）
      size = fileSize - offset;
    }
    if (size < headerSize || offset + size > fileSize) {
      break;
    }
    if (type == "ftyp") {
      unsigned char b[4] = {0};
      f.read((char*)b, 4);
      if (f.gcount() == 4 && majorBrand.empty()) {
        majorBrand.assign((char*)b, 4);
      }
    } else if (type == "moov") {
      moovBeforeMdat = mdatSeen ? 0 : 1;
    } else if (type == "mdat") {
      mdatSeen = true;
    }
    offset += size;
  }
  return 0;
}

//从候选集合里随机挑一个；集合为空时返回 fallback
template <typename T>
static T pickRandomValue(const std::vector<T>& candidates, const T& fallback) {
  if (candidates.empty()) {
    return fallback;
  }
  static thread_local std::mt19937 rng(std::random_device{}());
  std::uniform_int_distribution<size_t> dist(0, candidates.size() - 1);
  return candidates[dist(rng)];
}

//生成随机的 mp4 创建时间（ISO8601 UTC），用于让同源多次输出在文件层略有不同
static std::string randomCreationTime() {
  static thread_local std::mt19937 rng(std::random_device{}());
  std::uniform_int_distribution<int> year(2005, 2035), month(1, 12), day(1, 28);
  std::uniform_int_distribution<int> hour(0, 23), minute(0, 59), second(0, 59);
  char buf[32] = {0};
  snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
           year(rng), month(rng), day(rng), hour(rng), minute(rng), second(rng));
  return std::string(buf);
}

//zzy, twin-copy：最小视频衍生方案
//音频与视频均不重新编码，只重写 mp4 容器层（major brand / faststart / timescale / 创建时间等），
//使输出的文件层结构与原始素材不同，而音视频码流逐包保持一致。
PAG_API int remuxTwinCopy(const std::string& srcUrl, const std::string& tmpDir, const std::string& dstPath) {
  if (srcUrl.empty() || dstPath.empty()) {
    std::cerr << "remuxTwinCopy, invalid arguments" << std::endl;
    return -1;
  }

  //1. 远端素材先下载到本地（复用已有的 curlDownload）
  std::string srcPath = srcUrl;
  bool remote = pag::starts_with(srcUrl, "http://") || pag::starts_with(srcUrl, "https://");
  fs::path downloadDir;
  bool removeDownloadDir = false;
  if (remote) {
    if (tmpDir.empty()) {
      downloadDir = pag::create_temp_directory("twin_copy_");
      removeDownloadDir = true;
    } else {
      downloadDir = fs::path(tmpDir);
    }
    srcPath = (downloadDir / pag::getFileNameFromUrl(srcUrl)).string();
    printf("remuxTwinCopy, will download %s\n", srcUrl.c_str());
    if (curlDownload(srcUrl, srcPath) < 0) {
      printf("remuxTwinCopy, download failed: %s\n", srcUrl.c_str());
      if (removeDownloadDir) {
        fs::remove_all(downloadDir);
      }
      return -2;
    }
  }

  //2. 打开输入并探测流信息
  AVFormatContext* inCtx = nullptr;
  if (avformat_open_input(&inCtx, srcPath.c_str(), nullptr, nullptr) < 0) {
    std::cerr << "remuxTwinCopy, avformat_open_input failed: " << srcPath << std::endl;
    return -3;
  }
  if (avformat_find_stream_info(inCtx, nullptr) < 0) {
    std::cerr << "remuxTwinCopy, avformat_find_stream_info failed" << std::endl;
    avformat_close_input(&inCtx);
    return -4;
  }

  //3. 创建 mp4 输出上下文
  AVFormatContext* outCtx = nullptr;
  if (avformat_alloc_output_context2(&outCtx, nullptr, "mp4", dstPath.c_str()) < 0 || outCtx == nullptr) {
    std::cerr << "remuxTwinCopy, avformat_alloc_output_context2 failed" << std::endl;
    avformat_close_input(&inCtx);
    return -5;
  }

  //4. 仅复制音视频流的编码参数，不重新编码
  std::vector<int> streamMapping(inCtx->nb_streams, -1);
  bool hasValidStream = false;
  for (unsigned int i = 0; i < inCtx->nb_streams; i++) {
    AVStream* inStream = inCtx->streams[i];
    if (inStream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO &&
        inStream->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) {
      continue;
    }
    AVStream* outStream = avformat_new_stream(outCtx, nullptr);
    if (outStream == nullptr) {
      std::cerr << "remuxTwinCopy, avformat_new_stream failed" << std::endl;
      avformat_free_context(outCtx);
      avformat_close_input(&inCtx);
      return -6;
    }
    if (avcodec_parameters_copy(outStream->codecpar, inStream->codecpar) < 0) {
      std::cerr << "remuxTwinCopy, avcodec_parameters_copy failed" << std::endl;
      avformat_free_context(outCtx);
      avformat_close_input(&inCtx);
      return -7;
    }
    outStream->codecpar->codec_tag = 0;
    outStream->time_base = inStream->time_base;
    outStream->avg_frame_rate = inStream->avg_frame_rate;
    streamMapping[i] = outStream->index;
    hasValidStream = true;
  }
  if (!hasValidStream) {
    std::cerr << "remuxTwinCopy, no audio/video stream found" << std::endl;
    avformat_free_context(outCtx);
    avformat_close_input(&inCtx);
    return -8;
  }

  //5. 容器层差异化：先探测源的 mux 特征，再随机选取与源不同的目标值；
  //同一源多次 twin-copy 会因随机化而在文件层结构上略有不同。
  std::string srcBrand;
  int moovBeforeMdat = -1;
  probeSourceMux(srcPath, srcBrand, moovBeforeMdat);
  int srcVideoTimescale = 0;
  for (unsigned int i = 0; i < inCtx->nb_streams; i++) {
    if (inCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
      AVRational tb = inCtx->streams[i]->time_base;
      srcVideoTimescale = (tb.num > 0 && tb.den > 0) ? (tb.num == 1 ? tb.den : tb.den / tb.num) : 0;
      break;
    }
  }

  //major brand：从与源不同的候选中随机取
  std::vector<std::string> brandCandidates;
  for (const char* b : {"mp42", "isom", "mp41"}) {
    if (srcBrand != b) {
      brandCandidates.emplace_back(b);
    }
  }
  std::string targetBrand = pickRandomValue(brandCandidates, std::string("mp42"));

  //视频轨 timescale：从与源不同的候选中随机取
  std::vector<int> tsCandidates;
  for (int cand : {30000, 15360, 90000, 24000, 60000}) {
    if (cand != srcVideoTimescale) {
      tsCandidates.push_back(cand);
    }
  }
  int targetVideoTimescale = pickRandomValue(tsCandidates, 30000);

  //movie（mvhd）timescale：随机取
  std::vector<int> movieTsCandidates = {1000, 600, 30000, 90000, 24000, 10000};
  int targetMovieTimescale = pickRandomValue(movieTsCandidates, 1000);

  //顶层 box 布局：源已 faststart（moov 在 mdat 前）时输出普通布局，反之输出 faststart
  std::string targetMovflags = (moovBeforeMdat == 1) ? "" : "+faststart";

  //创建时间：随机取，保证每次输出在 mvhd/udta 层不同
  std::string targetCreationTime = randomCreationTime();

  printf("remuxTwinCopy, source mux: brand=%s, videoTimescale=%d, moovBeforeMdat=%d => target: brand=%s, videoTimescale=%d, movieTimescale=%d, movflags='%s', creationTime=%s\n",
         srcBrand.c_str(), srcVideoTimescale, moovBeforeMdat, targetBrand.c_str(), targetVideoTimescale,
         targetMovieTimescale, targetMovflags.c_str(), targetCreationTime.c_str());

  AVDictionary* muxOpts = nullptr;
  av_dict_set(&muxOpts, "brand", targetBrand.c_str(), 0);
  av_dict_set(&muxOpts, "video_track_timescale", std::to_string(targetVideoTimescale).c_str(), 0);
  av_dict_set(&muxOpts, "movie_timescale", std::to_string(targetMovieTimescale).c_str(), 0);
  if (!targetMovflags.empty()) {
    av_dict_set(&muxOpts, "movflags", targetMovflags.c_str(), 0);
  }
  av_dict_set(&outCtx->metadata, "creation_time", targetCreationTime.c_str(), 0);

  //6. 打开输出文件并写 header
  if (!(outCtx->oformat->flags & AVFMT_NOFILE)) {
    fs::path parent = fs::path(dstPath).parent_path();
    if (!parent.empty()) {
      std::error_code ec;
      fs::create_directories(parent, ec);
    }
    if (avio_open(&outCtx->pb, dstPath.c_str(), AVIO_FLAG_WRITE) < 0) {
      std::cerr << "remuxTwinCopy, avio_open failed: " << dstPath << std::endl;
      av_dict_free(&muxOpts);
      avformat_free_context(outCtx);
      avformat_close_input(&inCtx);
      return -9;
    }
  }
  if (avformat_write_header(outCtx, &muxOpts) < 0) {
    std::cerr << "remuxTwinCopy, avformat_write_header failed" << std::endl;
    av_dict_free(&muxOpts);
    if (!(outCtx->oformat->flags & AVFMT_NOFILE) && outCtx->pb) {
      avio_closep(&outCtx->pb);
    }
    avformat_free_context(outCtx);
    avformat_close_input(&inCtx);
    return -10;
  }
  av_dict_free(&muxOpts);

  //7. 逐包重封装（不做任何解码/编码）
  int ret = 0;
  AVPacket* pkt = av_packet_alloc();
  if (pkt == nullptr) {
    std::cerr << "remuxTwinCopy, av_packet_alloc failed" << std::endl;
    ret = -11;
  } else {
    while (av_read_frame(inCtx, pkt) >= 0) {
      int inIdx = pkt->stream_index;
      if (inIdx < 0 || (size_t)inIdx >= streamMapping.size() || streamMapping[inIdx] < 0) {
        av_packet_unref(pkt);
        continue;
      }
      int outIdx = streamMapping[inIdx];
      av_packet_rescale_ts(pkt, inCtx->streams[inIdx]->time_base, outCtx->streams[outIdx]->time_base);
      pkt->stream_index = outIdx;
      pkt->pos = -1;
      int wret = av_interleaved_write_frame(outCtx, pkt);
      av_packet_unref(pkt);
      if (wret < 0) {
        std::cerr << "remuxTwinCopy, av_interleaved_write_frame failed: " << wret << std::endl;
        ret = -12;
        break;
      }
    }
    av_packet_free(&pkt);
  }

  //8. 写 trailer 并释放资源
  if (av_write_trailer(outCtx) < 0 && ret == 0) {
    std::cerr << "remuxTwinCopy, av_write_trailer failed" << std::endl;
    ret = -13;
  }
  if (!(outCtx->oformat->flags & AVFMT_NOFILE) && outCtx->pb) {
    avio_closep(&outCtx->pb);
  }
  avformat_free_context(outCtx);
  avformat_close_input(&inCtx);

  if (removeDownloadDir) {
    fs::remove_all(downloadDir);
  }

  if (ret != 0) {
    //失败时清理半成品
    std::error_code ec;
    fs::remove(dstPath, ec);
  } else {
    printf("remuxTwinCopy, done: %s -> %s\n", srcUrl.c_str(), dstPath.c_str());
  }
  return ret;
}

}  // namespace movie


namespace pag {

#define TEST_DURATION 300
#define TEST_FPS 30
#define TEST_COMPOSITION_WIDTH 1080
#define TEST_COMPOSITION_HEIGHT 1920
#define TEST_IMAGE_WIDTH 512
#define TEST_IMAGE_HEIGHT 512

// 定义一些常量
#define MAX_CHARS_PER_LINE 16
#define FIT_CHARS_PER_LINE 12   //must less than MAX_CHARS_PER_LINE

int TimeToFrame(int time, float fps) {
    return (int)std::floor(time / 1000.0f * fps);
}

int LifetimeToFrameDuration(const movie::LifeTime& lifetime, float fps) {
    return TimeToFrame(lifetime.end_time, fps) - TimeToFrame(lifetime.begin_time, fps);
}


typedef std::set<std::pair<float, float>> FloatPairSet;
FloatPairSet strokeWidthSet = {
    //{fontsize, strokeWidth}
    //中心描边
    // {0.03,      0},
    // {0.05,      4},
    // {0.07,      5},
    // {0.1,       6}
    //外描边
    {0.03,      0},
    {0.05,      3*2},
    {0.07,      4*2},
    {0.1,       5*2}
};

float findValueFromFloatPairSet(const FloatPairSet &fps, float key) {
    for (auto it = fps.begin(); it!= fps.end(); ++it) {
        if (key < it->first) {
            if (it == fps.begin()) {
                return it->second;
            } else {
                auto prev = it;
                --prev;
                float slope = (it->second - prev->second) / (it->first - prev->first);
                return prev->second + slope * (key - prev->first);
            }
        } else {
            continue;
        }
    }
    //return last value
    return fps.rbegin()->second;
}

#define CenterContainCode \
  float obj_aspect = (float)obj_width / obj_height; \
  float region_aspect = (float)region_width / region_height; \
  int new_region_width = region_width; \
  int new_region_height = region_height; \
  if (obj_aspect > region_aspect) { \
    new_region_height = (int)(region_width / obj_aspect); \
  } else { \
    new_region_width = (int)(region_height * obj_aspect); \
  }

#define FillCode \
  float obj_aspect = (float)obj_width / obj_height; \
  float region_aspect = (float)region_width / region_height; \
  int new_region_width = region_width; \
  int new_region_height = region_height; \
  if (obj_aspect > region_aspect) { \
    new_region_width = (int)(region_height * obj_aspect); \
  } else { \
    new_region_height = (int)(region_width / obj_aspect); \
  }

void fitLocation(movie::Location& location, int obj_width, int obj_height, int screen_width, int screen_height) {
  if (location.fitMode.empty()) {
    return;
  }
  int region_width = screen_width * location.w;
  int region_height = screen_height * location.h;
  int center_x = screen_width * location.center_x;
  int center_y = screen_height * location.center_y;
  if (obj_width == 0 || obj_height == 0 || region_width == 0 || region_height == 0) {
    return;
  }
  if (location.fitMode == "fill") {
    //默认就是“中心”充满
    FillCode;
    //keep center unchanged
    location.w = (float)new_region_width / screen_width;
    location.h = (float)new_region_height / screen_height;
  } else if (location.fitMode == "center-contain") {
    //普通的contain模式，左右或者上下留黑边
    CenterContainCode;
    //keep center unchanged
    location.w = (float)new_region_width / screen_width;
    location.h = (float)new_region_height / screen_height;
  } else if (location.fitMode == "right-top-contain") {
    CenterContainCode;
    //在"center-contain"的基础上，移动到右上角，即左下角留黑边
    center_x += int((region_width - new_region_width) / 2);        //go to right so "+"
    center_y -= int((region_height - new_region_height) / 2);      //go to top so "-"
    location.center_x = (float)center_x / screen_width;
    location.center_y = (float)center_y / screen_height;
    location.w = (float)new_region_width / screen_width;
    location.h = (float)new_region_height / screen_height;
  } else {
    //not support
    std::cerr << "not support fitMode:" << location.fitMode << std::endl;
  }

  return;
}

PreComposeLayer* createVideoLayer(movie::VideoTrack* track, const movie::MovieSpec& spec, std::shared_ptr<JSONComposition>& jsonComposition) {
    int visual_width = spec.width * track->content.location.w;   //visual width, not video og width
    int visual_height = spec.height * track->content.location.h;
    volatile int video_width = track->content.width();
    volatile int video_height = track->content.height();

    //letter box mode as default
    if (visual_width * video_height < visual_height * video_width) {
      //fat video, keep visual width
      visual_height = visual_width * video_height / video_width;
    } else {
      //thin video, keep visual height
      visual_width = visual_height * video_width / video_height;
    }

    pag::FFFormatUtil ffutil(track->content.path);
    [[maybe_unused]]bool lowBitrateVideo = ffutil.bitRate() < 1200000;    //1.2Mbps as low bitrate video, I use it to judge 滚屏 or else not

    if (track->content.effect == "anti-watermark") {
      //test speed
      track->content.speed *= 1.05f;    //抽帧
      visual_width *= 0.95f;   //等比例变大
      visual_height *= 0.95f;  //等比例变大
    } else if (track->content.effect == "anti-duplicate") {
      //test speed
      track->content.speed *= 1.05f;    //抽帧
    }

    int video_fps = track->content.fps();
    auto vidComposition = new VideoComposition();
    vidComposition->id = UniqueID::Next();
    vidComposition->frameRate = video_fps * track->content.speed;
    vidComposition->duration = LifetimeToFrameDuration(track->lifetime, vidComposition->frameRate);
    vidComposition->backgroundColor = {0, 0, 0};     //hard code
    int ogCutFrom = track->content.cutFrom * track->content.speed;
    int ogDuration = (track->lifetime.end_time - track->lifetime.begin_time) * track->content.speed;
    auto videoSequence = ReadVideoSequenceFromFile(track->content.localPath(), 
      TimeToFrame(ogCutFrom, video_fps),
      TimeToFrame(ogCutFrom + ogDuration, video_fps), track->content.effect);
    if (videoSequence == nullptr) {
        std::cerr << "Error reading video file" << std::endl;
        delete vidComposition;
        return nullptr;
    }
    videoSequence->frameRate = vidComposition->frameRate;   //modify fps of video sequence
    videoSequence->composition = vidComposition;
    vidComposition->width = video_width;
    vidComposition->height = video_height;
    vidComposition->sequences.push_back(videoSequence);

    auto vidPreComposeLayer = new PreComposeLayer();
    vidPreComposeLayer->id = UniqueID::Next();
    vidPreComposeLayer->startTime = TimeToFrame(track->lifetime.begin_time, spec.fps);
    //zzy, must set compositionStartTime same as startTime, or it will be zero, and cause video start play from some middle point
    vidPreComposeLayer->compositionStartTime = vidPreComposeLayer->startTime;
    vidPreComposeLayer->duration = LifetimeToFrameDuration(track->lifetime, spec.fps);
    vidPreComposeLayer->transform = Transform2D::MakeDefault().release();
    //set transform
    vidPreComposeLayer->transform->anchorPoint->value.set(video_width/2, video_height/2);
    vidPreComposeLayer->transform->position->value.set(spec.width*track->content.location.center_x, spec.height*track->content.location.center_y);
    //check rotation
    //我实验了多次，发现只能在这里颠倒宽高，不知道为啥。
    //我本以为vidComposition->width也需要颠倒，transform->anchorPoint也需要颠倒，但是我试验了多次，结果都不对。我就不去扣那点源码了。
    //既然试验证明前面两个不需要颠倒，我就不管了。但是试验证明这个地方需要颠倒，好吧。
    int rotation = 360 - (int)videoSequence->rotation;
    if (rotation % 360 == 90 || rotation % 360 == 270) {
      //如果视频是需要旋转90度或270度，则需要颠倒宽高
      std::swap(video_width, video_height);
      std::cout << "createVideoLayer, video need rotate " << rotation << std::endl;
    } else if (rotation % 360 == 180) {
      std::cout << "createVideoLayer, video need rotate up side down " << rotation << std::endl;
    } else {
    }
    float scale_x = (float)visual_width/video_width;
    float scale_y = (float)visual_height/video_height;
    vidPreComposeLayer->transform->scale->value.set(scale_x, scale_y);
    vidPreComposeLayer->transform->rotation = new Property<float>((float)rotation);
    vidPreComposeLayer->timeRemap = new Property<float>(0);      //hard code
    vidPreComposeLayer->composition = vidComposition;


    //zzy, add effect for “查重”
    if (track->content.effect == "anti-duplicate") {
      //线性变换
      CornerPinEffect* cornerpin = new CornerPinEffect();
      const int scope = 10;
      int random_offset_1 = pag::get_random_int(-scope, scope);
      int random_offset_2 = pag::get_random_int(-scope, scope);
      int random_offset_3 = pag::get_random_int(-scope, scope);
      cornerpin->upperLeft = new Property<Point>(pag::Point::Make(0 - random_offset_1, 0 - random_offset_1));
      cornerpin->upperRight = new Property<Point>(pag::Point::Make(video_width, 0));     //the right corner is not changed because of a novel logo
      cornerpin->lowerLeft = new Property<Point>(pag::Point::Make(0 - random_offset_2, video_height + random_offset_2));
      cornerpin->lowerRight = new Property<Point>(pag::Point::Make(video_width + random_offset_3, video_height + random_offset_3));

      vidPreComposeLayer->effects.push_back(cornerpin);
    } else if (track->content.effect == "anti-watermark") {
#if 1
      //颜色外溢，这个终于达到了《爱在诀别前重生》的特效了（对于去水印，测吃有用），strength = 0.7f
      // auto bleed = new pag::LowFreqBleedEffect();
      // float radius = 400.0f;
      // float strength = 0.5f;  //经过测试，0.5都不行了，我哭了，暗水印看来攻克不下了
      // radius = std::max(0.0f, std::min(400.0f, radius));
      // strength = std::max(0.0f, std::min(1.0f, strength));
      // bleed->radius = new pag::Property<float>(radius);
      // bleed->strength = new pag::Property<float>(strength);
      // bleed->effectOpacity = new pag::Property<pag::Opacity>(255);
      // vidPreComposeLayer->effects.push_back(bleed);

      //天上掉下很多一闪一闪的星星
      auto stars = new pag::FallingStarsEffect();
      stars->starCount = new pag::Property<float>(4.0f);     //星星数量（网格密度）
      stars->starSize = new pag::Property<float>(0.04f);     //星星大小
      stars->fallSpeed = new pag::Property<float>(0.05f);    //下落速度
      stars->twinkleSpeed = new pag::Property<float>(6.0f);  //闪烁频率
      stars->effectOpacity = new pag::Property<pag::Opacity>(255);
      vidPreComposeLayer->effects.push_back(stars);
#endif

#if 0
      //非线形变换
      if (lowBitrateVideo) {
        //1. 水波纹（对于去水印，测吃有用）
        auto ripple = new pag::RippleEffect();
        ripple->rippleCenter = new Property<Point>(pag::Point::Make(360, 640));  //水波纹的中心点坐标
        ripple->radius = new Property<float>(1280.0f);  //水波纹的作用半径，覆盖整个视频，大于640
        ripple->amplitude = new Property<float>(1.5f);  //波动的振幅（高度）1.5f
        ripple->wavelength = new Property<float>(100.0f);  //波长（波纹之间的距离）
        ripple->pinning = new Property<bool>(false);  //是否固定边缘（防止边缘像素被拉扯出透明区域）
        ripple->phase = new Property<float>(0.0f);  //相位（用于控制波动动画，通常对其做关键帧动画）
        ripple->useFalloff = new Property<bool>(false);  //是否使用振幅衰减，测试用
        vidPreComposeLayer->effects.push_back(ripple);
      }
#endif

#if 1
      //3. 位置变换（对于去水印，测吃有用）
      CornerPinEffect* cornerpin = new CornerPinEffect();
      int random_seed = pag::get_random_int(0, 100);
      int random_height_offset_1 = pag::get_random_int(5, 10);
      int random_height_offset_2 = pag::get_random_int(5, 10);
      int random_width_offset_1 = pag::get_random_int(5, 10);
      int random_width_offset_2 = pag::get_random_int(5, 10);
      if (random_seed < 50) {
        cornerpin->upperLeft = new Property<Point>(pag::Point::Make(0 - random_width_offset_1, 0 - random_height_offset_1));
        cornerpin->upperRight = new Property<Point>(pag::Point::Make(video_width + random_width_offset_2, 0 + random_width_offset_2));
        cornerpin->lowerLeft = new Property<Point>(pag::Point::Make(0, video_height + random_height_offset_2));
        cornerpin->lowerRight = new Property<Point>(pag::Point::Make(video_width, video_height));
      } else {
        cornerpin->upperLeft = new Property<Point>(pag::Point::Make(0 - random_width_offset_2, 0 + random_width_offset_2)); 
        cornerpin->upperRight = new Property<Point>(pag::Point::Make(video_width + random_width_offset_1, 0 - random_height_offset_1));
        cornerpin->lowerLeft = new Property<Point>(pag::Point::Make(0, video_height));
        cornerpin->lowerRight = new Property<Point>(pag::Point::Make(video_width, video_height + random_height_offset_2));
      }
      vidPreComposeLayer->effects.push_back(cornerpin);
#endif
    } else if (track->content.effect == "anti-anime-watermark") {
      //ReadVideoSequenceFromFile happens ahead
      if (videoSequence && !videoSequence->eraseRegions.empty()) {
        auto* fastBlur = new pag::FastBlurEffect();
        fastBlur->blurriness = new pag::Property<float>(20.0f);
        fastBlur->blurDimensions = new pag::Property<pag::Enum>(0);
        fastBlur->repeatEdgePixels = new pag::Property<bool>(true);
        fastBlur->regions = videoSequence->eraseRegions;
        vidPreComposeLayer->effects.push_back(fastBlur);
      }

      //颜色外溢，这个终于达到了《爱在诀别前重生》的特效了（对于去水印，测吃有用）。现在已经没有用了，暗水印完全可以被识别出来。
      auto bleed = new pag::LowFreqBleedEffect();
      float radius = 400.0f;
      float strength = 0.7f;  //0.7f
      radius = std::max(0.0f, std::min(400.0f, radius));
      strength = std::max(0.0f, std::min(1.0f, strength));
      bleed->radius = new pag::Property<float>(radius);
      bleed->strength = new pag::Property<float>(strength);
      bleed->effectOpacity = new pag::Property<pag::Opacity>(255);
      vidPreComposeLayer->effects.push_back(bleed);
    } else if (track->content.effect == "anti-anime-info") {
      //ReadVideoSequenceFromFile happens ahead
      if (videoSequence && !videoSequence->eraseRegions.empty()) {
        auto* fastBlur = new pag::FastBlurEffect();
        fastBlur->blurriness = new pag::Property<float>(20.0f);
        fastBlur->blurDimensions = new pag::Property<pag::Enum>(0);
        fastBlur->repeatEdgePixels = new pag::Property<bool>(true);
        fastBlur->regions = videoSequence->eraseRegions;
        vidPreComposeLayer->effects.push_back(fastBlur);
      }
    } else if (!track->content.effect.empty()) {
      std::cout << "Unknown effect: " << track->content.effect << std::endl;
    }

    if (track->content.effect.empty() == false) {
      jsonComposition->setVideoLogBitrate(videoSequence->bitRate);
    }

    return vidPreComposeLayer;
}

//rgb(216, 27, 67) or rgba(255,255,255,1) or #FFF
movie::RGBA translateColor(const std::string& color_string) {
  movie::RGBA color = {255, 255, 255, 255};
  if (pag::starts_with(color_string, "rgba")) {
    std::regex regex_pattern(R"(rgba\(\s*(\d{1,3})\s*,\s*(\d{1,3})\s*,\s*(\d{1,3})\s*,\s*(\d+(\.\d+)?)\s*\))");
    std::smatch match;
    if (std::regex_match(color_string, match, regex_pattern)) {
        // 提取 RGB 分量
        color.r = std::stoi(match[1].str());
        color.g = std::stoi(match[2].str());
        color.b = std::stoi(match[3].str());
        color.a = std::stof(match[4].str()) * 255;
    } else {
        std::cout << "输入字符串不匹配 RGBA 格式" << std::endl;
    }
  } else if (pag::starts_with(color_string, "rgb")) {
    std::regex regex_pattern(R"(rgb\(\s*(\d{1,3})\s*,\s*(\d{1,3})\s*,\s*(\d{1,3})\s*\))");
    std::smatch match;
    if (std::regex_match(color_string, match, regex_pattern)) {
        // 提取 RGB 分量
        color.r = std::stoi(match[1].str());
        color.g = std::stoi(match[2].str());
        color.b = std::stoi(match[3].str());
    } else {
        std::cout << "输入字符串不匹配 RGBA 格式" << std::endl;
    }
  } else if (pag::starts_with(color_string, "#")) {
    // 定义正则表达式
    std::regex regex_pattern("^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6})$");
    std::smatch match;
    // 检查是否匹配
    if (std::regex_match(color_string, match, regex_pattern)) {
        std::string hex = match[1]; // 提取颜色部分
        if (hex.size() == 3) {
            // 如果是简写形式，例如 #FFF
            color.r = std::stoi(std::string(2, hex[0]), nullptr, 16);
            color.g = std::stoi(std::string(2, hex[1]), nullptr, 16);
            color.b = std::stoi(std::string(2, hex[2]), nullptr, 16);
        } else if (hex.size() == 6) {
            // 如果是标准形式，例如 #FFFFFF
            color.r = std::stoi(hex.substr(0, 2), nullptr, 16);
            color.g = std::stoi(hex.substr(2, 2), nullptr, 16);
            color.b = std::stoi(hex.substr(4, 2), nullptr, 16);
        } else {
            std::cerr << "Invalid color code format." << std::endl;
        }
    } else {
        std::cerr << "Invalid color code: " << color_string << std::endl;
    }
  }
  return color;
}

//static bool isLineBreak(char32_t unicode) {
//    return unicode == U'\n' ||   // Line Feed
//           unicode == U'\r' ||   // Carriage Return
//           unicode == U'\u2028' || // Line Separator
//           unicode == U'\u2029';  // Paragraph Separator
//}

//static bool isUnicodeSpace(char32_t ch) {
//    static const std::unordered_set<char32_t> unicode_spaces = {
//        U' ',  // U+0020 空格
//        U'\t', U'\n', U'\r', U'\f', U'\v',  // 控制字符
//        U'\u00A0',  // 不间断空格 (No-Break Space)
//        U'\u1680',  // Ogham Space Mark
//        U'\u2000', U'\u2001', U'\u2002', U'\u2003', U'\u2004', U'\u2005',
//        U'\u2006', U'\u2007', U'\u2008', U'\u2009', U'\u200A',  // 多种空格
//        U'\u202F',  // Narrow No-Break Space
//        U'\u205F',  // Medium Mathematical Space
//        U'\u3000'   // Ideographic Space (全角空格)
//    };
//    return unicode_spaces.find(ch) != unicode_spaces.end();
//}

//static bool isEnglishPunctuation(char32_t ch) {
//    static const std::unordered_set<char32_t> englishPunctuationSet = {
//        U'.', U',', U';', U':', U'?', U'!', U'\'', U'"',
//        U'(', U')', U'[', U']', U'{', U'}', U'-', U'_',
//        U'/', U'\\', U'@', U'#', U'&', U'*', U'%', U'+', U'=', U' ',
//        U'“', U'”', U'‘', U'’', U'—', U'…', U'·'    //中文，但是只占半个字符
//    };
//    return englishPunctuationSet.find(ch) != englishPunctuationSet.end();
//}
//
//static bool isChinesePunctuation(char32_t ch) {
//    static const std::unordered_set<char32_t> chinesePunctuationSet = {
//        U'。', U'，', U'、', U'？', U'！', U'：', U'；',
//        U'（', U'）', U'【', U'】', U'《', U'》', U'〈', U'〉', U'～', U'\u3000'
//    };
//    return chinesePunctuationSet.find(ch) != chinesePunctuationSet.end();
//}

TextLayer* createTextLayer(const std::string& text, movie::TitileContent* content, const movie::LifeTime& lifetime, const movie::MovieSpec& spec) {
  int visual_width = std::min(spec.width, spec.height) * content->fontSize;
  int visual_height = visual_width;
  
  auto textLayer = new TextLayer();
  textLayer->id = UniqueID::Next();
  textLayer->startTime = TimeToFrame(lifetime.begin_time, spec.fps);
  textLayer->duration = LifetimeToFrameDuration(lifetime, spec.fps);
  textLayer->transform = Transform2D::MakeDefault().release();
  textLayer->transform->anchorPoint->value.set(0, 0); //hard code
  textLayer->transform->position->value.set(spec.width*content->location.center_x, spec.height*content->location.center_y);
  textLayer->timeRemap = new Property<float>(0);      //hard code

  auto textData = new TextDocument();
  textData->fontSize = std::max(visual_width, visual_height);     //in pixel
  // textData->fontStyle = "bold"; //hardcode, SHOULD NOT BE USED if the font family does not support the style
  textData->text = text;
  if (!content->fontFamilyName.empty()) {
    textData->fontFamily = findEnglishFontName(pag::getFileNameWithoutExtension(content->fontFamilyName));     //set by json
  }
  if (!content->textColor.empty()) {
    auto c = translateColor(content->textColor);
    textData->fillColor = Color{c.r, c.g, c.b};
    textData->fillAlpha = c.a;
  }
  if (!content->stroke.empty()) {
    textData->applyStroke = true;
    auto c = translateColor(content->stroke);
    textData->strokeColor = Color{c.r, c.g, c.b};
    textData->strokeAlpha = c.a;
    textData->strokeWidth = findValueFromFloatPairSet(strokeWidthSet, content->fontSize);
    textData->strokeOverFill = false; //先描边再填充，这样可以实现外描边效果
    textData->tracking = textData->strokeWidth * 1000 * 0.7 / textData->fontSize;   //横向间距，如果使用了外描边
  }
  textData->justification = pag::ParagraphJustification::CenterJustify;   //hard code

  textLayer->sourceText = new Property<TextDocumentHandle>(pag::TextDocumentHandle(textData));
//  std::cout << "createTextLayer, fontFamily:" << textData->fontFamily 
//      << ", color:" << (int)textData->fillColor.red << "|" << (int)textData->fillColor.green << "|" << (int)textData->fillColor.blue
//      << ", stroke:" << (int)textData->strokeColor.red << "|" << (int)textData->strokeColor.green << "|" << (int)textData->strokeColor.blue << ", width:" << textData->strokeWidth
//      << ", start:" << textLayer->startTime << ", duration:" << textLayer->duration << std::endl;
  return textLayer;
}

std::vector<TextLayer*> createTextLayers(movie::Track* track, const movie::MovieSpec& spec) {
    std::vector<TextLayer*> textLayers;
    movie::TitileContent* content = nullptr;
    if (track->type == "title") {
      content = &static_cast<movie::TitleTrack*>(track)->content;
      auto textLayer = createTextLayer(content->text, content, track->lifetime, spec);
      textLayers.push_back(textLayer);
    } else if (track->type == "subtitle") {
      content = &static_cast<movie::SubtitleTrack*>(track)->content;
      for (auto sentence : content->sentences) {
        movie::LifeTime lifetime;
        lifetime.begin_time = track->lifetime.begin_time + sentence.begin_time;
        if (lifetime.begin_time >= track->lifetime.end_time) {
          break;
        }
        lifetime.end_time = std::min(track->lifetime.begin_time + sentence.end_time, track->lifetime.end_time);
        
        // 将 UTF-8 字符串转换为 Unicode 字符串（char32_t）
        std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
        std::u32string unicodeStr = converter.from_bytes(sentence.text);
        int charCount = (int)unicodeStr.length();
        if (charCount >= MAX_CHARS_PER_LINE) {
          if (charCount >= FIT_CHARS_PER_LINE * 2) {
            //seperate text into multiple lines
            int lineCount = (int)std::ceil((float)charCount / FIT_CHARS_PER_LINE);
            int charPerLine = (int)std::round((float)charCount / lineCount);
            int durPerLine = (int)std::round((float)(lifetime.end_time - lifetime.begin_time) / lineCount);
            // std::cout << "sentence text too long, text:" << sentence.text << ", length:" << charCount << ", lineCount:" << lineCount << ", charPerLine:" << charPerLine << ", durPerLine:" << durPerLine << std::endl;
            for (int i=0; i<lineCount; i++) {
              movie::LifeTime lineLifetime;
              lineLifetime.begin_time = lifetime.begin_time + i * durPerLine;
              lineLifetime.end_time = std::min(lineLifetime.begin_time + durPerLine, lifetime.end_time);

              std::u32string subUnicodeText = (i == lineCount - 1) ? unicodeStr.substr(i*charPerLine) : unicodeStr.substr(i*charPerLine, charPerLine);
              std::string utf8SubText = converter.to_bytes(subUnicodeText);

              auto textLayer = createTextLayer(utf8SubText, content, lineLifetime, spec);
              textLayers.push_back(textLayer);
            }
          } else {
            //insert "\n"
            unicodeStr.insert(FIT_CHARS_PER_LINE, 1, U'\n');
            std::string utf8Str = converter.to_bytes(unicodeStr);
            auto textLayer = createTextLayer(utf8Str, content, lifetime, spec);
            textLayers.push_back(textLayer);
          }
        } else {
          auto textLayer = createTextLayer(sentence.text, content, lifetime, spec);
          textLayers.push_back(textLayer);  
        }
      }
    }
    return textLayers;
}

int testTheTextLines(const std::string& fontFamilyName, const std::string& text, int fontSize, int leading, int tracking, int boxWidth) {
  //test to get the exact text lines
  auto textData = new TextDocument();
  textData->fontSize = fontSize;
  textData->text = text;
  if (!fontFamilyName.empty()) {
    textData->fontFamily = findEnglishFontName(pag::getFileNameWithoutExtension(fontFamilyName));     //set by json
  }
  textData->justification = pag::ParagraphJustification::LeftJustify;   //hard code
  textData->leading = leading;
  textData->tracking = std::max(std::min((int)std::round(tracking * 1000.0f / fontSize), 1000), 0);   //横向间距，protect tracking
  //// box text will affect the real anchor point, so we can hard code it to the top-center of a paragraph(x=w/2, y=0)
  textData->boxText = true;     //hard code
  textData->boxTextSize = pag::Point::Zero();
  // set the boxTextSize exactly same as the paragraph size, so that the real anchor point is the top-center
  textData->boxTextSize.x = boxWidth;
  textData->boxTextSize.y = 1920*1000;   //very big value, enough to carry the long text
  textData->boxTextPos = pag::Point::Make((int)(textData->boxTextSize.x*(-0.5)), 0);    //y is top and x is minus center
  textData->firstBaseLine = 0;   //hard code
  textData->avoidFirstPunctuation = true;
  //use "GetLines" in TextRenderer.cpp to get the precise text lines
  auto [lines, bounds] = pag::GetLines(textData, nullptr);
  delete textData;
  return (int)lines.size();
}

movie::ArticleParagraph generateParagraph(const std::string& fontFamilyName, const std::string& text, int fontSize, 
      int leading/*纵向*/, int tracking/*横向*/, int boxWidth, bool indented) {
  std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
  std::u32string unicodeStr = converter.from_bytes(text);
  if (indented) {
    // std::u32string indent1(1, U'\u3000');  // `\u3000` 为全角空格，更适合中文缩进
    //但是有的字体不能处理全角空格，比如“阿里巴巴普惠体-常规.ttf”，所以都用半角
    std::u32string indent(6, U' ');
    unicodeStr = indent + unicodeStr;
  }

  movie::ArticleParagraph p;
  p.text = converter.to_bytes(unicodeStr);
  //test to get the exact text lines
  int lines = testTheTextLines(fontFamilyName, p.text, fontSize, leading, tracking, boxWidth);
  p.heightInP = lines * leading;
  // std::cout << "generateParagraph, get one, text:" << p.text << ", height:" << p.heightInP << ", lines:" << lines << ", font size:" << fontSize
  //   << ", leading:" << leading << ", tracking:" << tracking << ", box width:" << boxWidth << std::endl;
  return p;
}

int getArticleDuration(movie::ArticleTrack* articleTrack, int width, int height) {
  //tricky: 可以只考虑文章的长度，不用考虑第一段从哪个位置开始，最后一段在哪个位置结束。
  //因为一般情况下第一段是从中间位置开始，所以结束也在中间位置结束
  int articleHeight = 0;
  int fontSize = std::round(std::min(width, height) * articleTrack->content.fontSize);
  //vertial space in pixels
  int spaceInP = std::round(articleTrack->content.paragraphSpacing * fontSize);
  float speedInP = height * articleTrack->content.speed;
  for (auto& p : articleTrack->content.paragraphs) {
    articleHeight += p.heightInP + spaceInP;
  }
  articleHeight -= spaceInP;  //minus the last space

  articleHeight -= 3*(fontSize + spaceInP);  //workround: minus some lines height to make it look better when the last line stops

  int duration = std::round((float)articleHeight * 1000 / speedInP);
  duration += articleTrack->content.freezeBeginTime;
  duration += articleTrack->content.freezeEndTime;
  return duration;
}

std::vector<Layer*> createArticleRelatedLayers(movie::ArticleTrack* articleTrack, const movie::MovieSpec& spec) {
  std::vector<Layer*> layers;
  movie::ArticleContent* content = &articleTrack->content;
  int width = spec.width;
  int height = spec.height;
  int fontSize = std::round(std::min(width, height) * content->fontSize);
  int leadingInP = std::ceil(content->verticalSpacing * fontSize) + fontSize;
  int trackingInP = std::ceil(content->horizontalSpacing * fontSize);
  int boxWidth = std::round(width * (content->horizontalVisibleScope.right - content->horizontalVisibleScope.left));
  boxWidth -= std::round(content->horizontalVisibleScope.indent * fontSize) * 2;
  boxWidth = boxWidth - boxWidth % (fontSize+trackingInP);
  float speedInP = height * content->speed;
  float movePerFrame = speedInP / spec.fps;
  int startPosition = std::round(content->startPosition * height);
  int startPositionFrame = std::round((content->startPosition * height) / movePerFrame);
  //how many frames of the "begin freeze" will occupy
  int framesOfBeginFreeze = std::round(content->freezeBeginTime / 1000.0f * spec.fps);
  int framesOfEndFreeze = std::round(content->freezeEndTime / 1000.0f * spec.fps);
  int duration = getArticleDuration(articleTrack, width, height);
  int totalFrames = std::round(duration / 1000.0f * spec.fps);
  //the frame point before the "end freeze" starts
  int framesBeforeEndFreeze = totalFrames - framesOfEndFreeze;
  int visibleWidth = std::round(width * (content->horizontalVisibleScope.right - content->horizontalVisibleScope.left));
  int visibleHeight = std::round(height * (content->verticalVisibleScope.bottom - content->verticalVisibleScope.top));
  int visibleMiddleX = std::round(width * (content->horizontalVisibleScope.left + content->horizontalVisibleScope.right) / 2);
  int visibleMiddleY = std::round(height * (content->verticalVisibleScope.top + content->verticalVisibleScope.bottom) / 2);

  //step 1: create bgc layer(background color)
  if (!content->backgroundColor.empty()) {
    auto c = translateColor(content->backgroundColor);
    auto bgColor = Color{c.r, c.g, c.b};
    auto solidLayer = new SolidLayer();
    solidLayer->id = UniqueID::Next();
    solidLayer->startTime = 0;      //hard code
    solidLayer->duration = TimeToFrame(spec.stories[0].duration, spec.fps);
    solidLayer->transform = Transform2D::MakeDefault().release();
    solidLayer->transform->anchorPoint->value.set(visibleMiddleX, visibleMiddleY);
    solidLayer->transform->position->value.set(visibleMiddleX, visibleMiddleY);
    solidLayer->transform->opacity = new Property<Opacity>(c.a);      //hard code
    solidLayer->timeRemap = new Property<float>(0);      //hard code
    solidLayer->name = "纯色背景";
    //暂时忽略蒙板masks，来年再做
    auto maskData = new MaskData();
    maskData->id = UniqueID::Next();
    auto pathData = std::make_shared<PathData>();
    auto top = visibleMiddleY - visibleHeight/2;
    auto bottom = visibleMiddleY + visibleHeight/2;
    auto left = visibleMiddleX - visibleWidth/2;
    auto right = visibleMiddleX + visibleWidth/2;
    if (content->backgroundShape == "rectangle") {
      pathData->moveTo(left, top);
      pathData->lineTo(right, top);
      pathData->lineTo(right, bottom);
      pathData->lineTo(left, bottom);
      pathData->close();  //close will make it a closed path
    } else if (content->backgroundShape == "round-rectangle") {

    } else if (content->backgroundShape == "hexagon") {
      int radius = std::round(std::min(visibleWidth, visibleHeight) / 20.0f);
      pathData->moveTo(left + radius, top);
      pathData->lineTo(right - radius, top);
      pathData->lineTo(right, top + radius);
      pathData->lineTo(right, bottom - radius);
      pathData->lineTo(right - radius, bottom);
      pathData->lineTo(left + radius, bottom);
      pathData->lineTo(left, bottom - radius);
      pathData->lineTo(left, top + radius);
      pathData->close();  //close will make it a closed path
    } else {
      std::cerr << "Invalid background shape: " << content->backgroundShape << std::endl;
    }
    
    maskData->maskPath = new Property<PathHandle>(pathData);
    maskData->maskOpacity = new Property<Opacity>(255);      //hard code
    maskData->maskExpansion = new Property<float>(0);      //hard code
    solidLayer->masks.push_back(maskData);

    solidLayer->solidColor = bgColor;
    solidLayer->width = width;
    solidLayer->height = height;
      
    layers.push_back(solidLayer);
  }

  //step 2: create shape layer for "遮罩"
  auto shapeLayer = new ShapeLayer();
  shapeLayer->id = UniqueID::Next();
  shapeLayer->startTime = 0;      //hard code
  shapeLayer->duration = TimeToFrame(spec.stories[0].duration, spec.fps);
  shapeLayer->transform = Transform2D::MakeDefault().release();
  shapeLayer->transform->anchorPoint->value.set(0, 0);                //hard code
  shapeLayer->transform->position->value.set(visibleMiddleX, visibleMiddleY);
  shapeLayer->timeRemap = new Property<float>(0);                     //hard code
  shapeLayer->name = "文字遮罩";
  shapeLayer->isActive = false;      //de-active by default

  auto shapeElement = new ShapeGroupElement();
  shapeElement->transform = new ShapeTransform();
  shapeElement->transform->anchorPoint = new Property<Point>(pag::Point::Make(0, 0));      //hard code
  shapeElement->transform->position = new Property<Point>(pag::Point::Make(0, 0));         //hard code
  shapeElement->transform->scale = new Property<Point>(pag::Point::Make(1, 1));            //hard code
  shapeElement->transform->skew = new Property<float>(0);             //hard code
  shapeElement->transform->skewAxis = new Property<float>(0);         //hard code
  shapeElement->transform->rotation = new Property<float>(0);         //hard code
  shapeElement->transform->opacity = new Property<Opacity>(255);      //hard code

  auto rectElement = new RectangleElement();
  rectElement->size = new Property<Point>(pag::Point::Make(visibleWidth, visibleHeight - int(content->verticalVisibleScope.indent*fontSize*2)));
  rectElement->position = new Property<Point>(pag::Point::Make(0, 0));        //hard code
  rectElement->roundness = new Property<float>(0);                            //hard code
  shapeElement->elements.push_back(rectElement);
  auto strokeElement = new StrokeElement();
  strokeElement->color = new Property<pag::Color>(pag::White);                //hard code
  strokeElement->opacity = new Property<Opacity>(255);                        //hard code
  strokeElement->strokeWidth = new Property<float>(0);                        //hard code
  strokeElement->miterLimit = new Property<float>(4);                         //hard code
  shapeElement->elements.push_back(strokeElement);
  auto fillElement = new FillElement();
  fillElement->color = new Property<pag::Color>(pag::White);                  //hard code
  fillElement->opacity = new Property<Opacity>(255);                          //hard code
  shapeElement->elements.push_back(fillElement);
  
  shapeLayer->contents.push_back(shapeElement);
  //no need to push shapeLayer to layers, because it is invisible
  //layers.push_back(shapeLayer);

  //step 2: create text layers
  int frame = 0;
  int spaceInP = std::round(content->paragraphSpacing * fontSize);    //vertial space in pixels
  int index = 0;
  for (auto& p : content->paragraphs) {
    index ++;
    // get paragraph height in pixels
    auto heightInP = p.heightInP;
    // step 1: create text data
    auto textData = new TextDocument();
    textData->fontSize = fontSize;
    textData->text = p.text;
    if (!content->fontFamilyName.empty()) {
      textData->fontFamily = findEnglishFontName(pag::getFileNameWithoutExtension(content->fontFamilyName));     //set by json
    }
    if (!content->textColor.empty()) {
      if (index == 1) {
        if (content->enableHighLight) {
          textData->fillColor = Color{230, 59, 0};      //first paragraph's color is orange
          textData->fillAlpha = 255;
          //textData->fillColor = Color{255, 248, 8};   //lime
        }
      } else {
        auto c = translateColor(content->textColor);
        textData->fillColor = Color{c.r, c.g, c.b};
        textData->fillAlpha = c.a;
      }
    }
    if (!content->stroke.empty()) {
      textData->applyStroke = true;
      auto c = translateColor(content->stroke);
      textData->strokeColor = Color{c.r, c.g, c.b};
      textData->strokeAlpha = c.a;
      textData->strokeWidth = findValueFromFloatPairSet(strokeWidthSet, content->fontSize);
      textData->strokeOverFill = false; //先描边再填充，这样可以实现外描边效果
    }
    textData->justification = pag::ParagraphJustification::LeftJustify;   //hard code
    textData->leading = leadingInP;
    textData->tracking = std::max(std::min((int)std::round(trackingInP * 1000.0f / fontSize), 1000), 0);   //横向间距，protect tracking
    //// box text will affect the real anchor point, so we can hard code it to the top-center of a paragraph(x=w/2, y=0)
    textData->boxText = true;     //hard code
    textData->boxTextSize = pag::Point::Zero();
    // set the boxTextSize exactly same as the paragraph size, so that the real anchor point is the top-center
    textData->boxTextSize.x = boxWidth;
    textData->boxTextSize.y = heightInP;
    textData->boxTextPos = pag::Point::Make((int)(textData->boxTextSize.x*(-0.5)), 0);    //y is top and x is minus center
    textData->firstBaseLine = 0;   //hardcode
    textData->avoidFirstPunctuation = true;
    
    //step 2: create text layer
    auto textLayer = new TextLayer();
    textLayer->id = UniqueID::Next();
    textLayer->transform = Transform2D::MakeDefault().release();
    textLayer->transform->anchorPoint->value.set(0, 0); //hard code
    textLayer->transform->position->value.set(width/2, height/2);    //hard code
    textLayer->timeRemap = new Property<float>(0);      //hard code
    textLayer->sourceText = new Property<TextDocumentHandle>(pag::TextDocumentHandle(textData));
    textLayer->trackMatteType = TrackMatteType::Alpha;
    textLayer->trackMatteLayer = shapeLayer;  //set shaper layer to text layer as matte(遮罩)
      
    //step 3: create key frames for movement
    std::vector<Keyframe<pag::Point>*> keyframes = {};
    Frame idealDuration = std::round((heightInP + spaceInP + height) / movePerFrame);
    if (frame < startPositionFrame) {
      //first few paragrahs(have still times)
      textLayer->startTime = 0;
      textLayer->duration = idealDuration - startPositionFrame + frame + framesOfBeginFreeze;
      //if the key frame's start time is bigger than the layer's start time, the layer is still until the key frame's start time
      //this is perfect for the "still and move" case
      auto keyFrame = new SingleEaseKeyframe<pag::Point>();
      keyFrame->startTime = textLayer->startTime + framesOfBeginFreeze;
      keyFrame->endTime = textLayer->startTime + textLayer->duration;
      keyFrame->startValue = pag::Point::Make(visibleMiddleX, (int)(height - startPosition + std::round(frame * movePerFrame)));                       //from bottom 
      keyFrame->endValue = pag::Point::Make(visibleMiddleX, - heightInP - spaceInP);          //to top
      keyFrame->interpolationType = KeyframeInterpolationType::Linear;  //hard code
      keyframes.push_back(keyFrame);
    } else {
      //after the first few paragrahs
      textLayer->startTime = frame - startPositionFrame + framesOfBeginFreeze;
      
      //cut the duration if it is beyond the "end freeze" point
      if (textLayer->startTime + idealDuration > framesBeforeEndFreeze) {
        Frame cutDuration = framesBeforeEndFreeze - textLayer->startTime;
        //this text's lifetime go beyond the "end freeze" point and we could not let it move after the "end freeze" point 
        //so cut it by recalculating the key frame, and make it stop at the very "end freeze" point 
        //and also make the duration longer so it will be still after key frame ends and keep still to the end of the article
        auto keyFrame = new SingleEaseKeyframe<pag::Point>();
        keyFrame->startTime = textLayer->startTime;
        keyFrame->endTime = textLayer->startTime + cutDuration;
        keyFrame->startValue = pag::Point::Make(visibleMiddleX, height);                                //from bottom
        keyFrame->endValue = pag::Point::Make(visibleMiddleX, height - int(cutDuration * movePerFrame));      //to top
        keyFrame->interpolationType = KeyframeInterpolationType::Linear;  //hard code
        keyframes.push_back(keyFrame);

        //set the duration of the remaining text to the end of article
        textLayer->duration = totalFrames - textLayer->startTime;
      } else {
        //the text's lifetime doesn't go beyond the "end freeze" point
        //so no need to cut it, and let it go
        auto keyFrame = new SingleEaseKeyframe<pag::Point>();
        keyFrame->startTime = textLayer->startTime;
        keyFrame->endTime = textLayer->startTime + idealDuration;
        keyFrame->startValue = pag::Point::Make(visibleMiddleX, height);                    //from bottom
        keyFrame->endValue = pag::Point::Make(visibleMiddleX, - heightInP - spaceInP);      //to top
        keyFrame->interpolationType = KeyframeInterpolationType::Linear;  //hard code
        keyframes.push_back(keyFrame);

        textLayer->duration = idealDuration;
      }
    }
    if (textLayer->transform->position) {
      delete textLayer->transform->position;
    }
    textLayer->transform->position = new AnimatableProperty<pag::Point>(keyframes);
    //add one text layer to layers
    layers.push_back(textLayer);
    //IMPORTANT: update frame for the next paragraph
    frame += std::round((heightInP + spaceInP) / movePerFrame);
    // std::cout << "paragraph height:" << heightInP << ", space:" << spaceInP 
    //   << ", start:" << textLayer->startTime << ", duration:" << textLayer->duration
    //   << ", frame:" << frame << ", movePerFrame:" << movePerFrame << std::endl;
  }

  return layers;
}

ImageLayer* createImageLayer2(movie::ImageContent* content, const movie::LifeTime& lifetime, const movie::MovieSpec& spec) {
  int visual_width = spec.width * content->location.w;   //visual width, not image og width
  int visual_height = spec.height * content->location.h;

  auto imageWidth = content->width();
  auto imageHeight = content->height();
  auto imageLayer = new ImageLayer();
  imageLayer->id = UniqueID::Next();
  imageLayer->name = "image_xxx";           //hardcode
  imageLayer->startTime = TimeToFrame(lifetime.begin_time, spec.fps);
  imageLayer->duration = LifetimeToFrameDuration(lifetime, spec.fps);
  imageLayer->transform = Transform2D::MakeDefault().release();
  imageLayer->transform->anchorPoint->value.set(imageWidth/2, imageHeight/2);
  imageLayer->transform->position->value.set(spec.width*content->location.center_x, spec.height*content->location.center_y);
  float scale_x = (float)visual_width/imageWidth;
  float scale_y = (float)visual_height/imageHeight;
  imageLayer->transform->scale->value.set(scale_x, scale_y);

  imageLayer->timeRemap = new Property<float>(0);      //hard code
  imageLayer->imageBytes = new ImageBytes();
  imageLayer->imageBytes->id = UniqueID::Next();
  imageLayer->imageBytes->width = imageWidth;
  imageLayer->imageBytes->height = imageHeight;
  imageLayer->imageBytes->fileBytes = ByteData::FromPath(content->localPath()).release();

  //test code
  // {
  //     //hard code animation: scale
  //     auto keyFrame1 = new SingleEaseKeyframe<pag::Point>();
  //     keyFrame1->startTime = -200;
  //     keyFrame1->endTime = imageLayer->duration;
  //     keyFrame1->startValue = pag::Point::Make(spec.width*content->location.center_x, 2400.0);   //set by json
  //     keyFrame1->endValue = pag::Point::Make(spec.width*content->location.center_x, 0.0f);   //set by json
  //     keyFrame1->interpolationType = KeyframeInterpolationType::Linear;  //hard code
  //     std::vector<Keyframe<pag::Point>*> keyframes = {};
  //     keyframes.push_back(keyFrame1);
  //     //release former scale property
  //     if (imageLayer->transform->position) {
  //       delete imageLayer->transform->position;
  //     }
  //     imageLayer->transform->position = new AnimatableProperty<pag::Point>(keyframes);
  //   }
  return imageLayer;
}

ImageLayer* createImageLayer(movie::Track* track, const movie::MovieSpec& spec) {
  movie::ImageContent* content = &static_cast<movie::ImageTrack*>(track)->content;
  return createImageLayer2(content, track->lifetime, spec);
}

#define CREATE_AUDIO_SOURCE(typedTrack, spec) \
    audioSource = std::make_shared<PAGAudioSource>(typedTrack->content.localPath().c_str(), typedTrack->type == "voice" ? AudioSourceType::Voice : AudioSourceType::Bgm); \
    audioSource->setStartFrame(TimeToFrame(typedTrack->lifetime.begin_time, spec.fps)); \
    audioSource->setDuration(LifetimeToFrameDuration(typedTrack->lifetime, spec.fps)); \
    audioSource->setSpeed(typedTrack->content.speed); \
    audioSource->setCutFrom(1000*(int64_t)(typedTrack->content.cutFrom * typedTrack->content.speed)); \
    audioSource->setVolumeForMix(typedTrack->content.mixVolume); \
    audioSource->setLoop(typedTrack->content.loop);

std::shared_ptr<PAGAudioSource> createAudioSource(const std::string& type, movie::Track* track, const movie::MovieSpec& spec) {
  std::shared_ptr<PAGAudioSource> audioSource;
  if (type == "music") {
    auto typedTrack = static_cast<movie::MusicTrack*>(track);
    CREATE_AUDIO_SOURCE(typedTrack, spec);
    if (typedTrack->content.enhance) {
      audioSource->setSuppress(true);   //"enhance" 响度统一
    }
  } else if (type == "voice") {
    auto typedTrack = static_cast<movie::VoiceTrack*>(track);
    CREATE_AUDIO_SOURCE(typedTrack, spec);
  } else if (type == "video") {
    auto typedTrack = static_cast<movie::VideoTrack*>(track);
    CREATE_AUDIO_SOURCE(typedTrack, spec);
  }
  return audioSource;
}

// 处理单个 video track：初始化内容、创建视频图层并挂到 composition、按需添加音频源。
// 成功返回 true；失败时已打印错误日志，调用方应返回 nullptr 终止 Load。
bool addVideoTrackLayers(movie::VideoTrack* track,
                         const movie::MovieSpec& spec,
                         const std::string& tmpDir,
                         VectorComposition* vecComposition,
                         std::shared_ptr<JSONComposition>& jsonComposition) {
  if (track->content.init(tmpDir) < 0) {
    std::cerr << "Error initializing video track, path:" << track->content.path << std::endl;
    return false;
  }
  //printf("video track, path:%s\n", track->content.path.c_str());
  auto vidPreComposeLayer = createVideoLayer(track, spec, jsonComposition);
  if (vidPreComposeLayer == nullptr) {
    std::cerr << "Error creating video layer, maybe codec not support" << std::endl;
    return false;
  }
  vecComposition->layers.push_back(vidPreComposeLayer);
  //zzy, must set "containingComposition" for fps sampler
  vidPreComposeLayer->containingComposition = vecComposition;
  auto pagVideoLayer = std::make_shared<PAGComposition>(nullptr, vidPreComposeLayer);
  //zzy, must set frame rate in case of null PAGFile, but it is different from "setFrameRate"
  pagVideoLayer->setVideoFrameRate(spec.fps);
  jsonComposition->addLayer(pagVideoLayer);

  //add audio source
  if (track->content.mixVolume > MIN_VOLUME) {
    auto audioSource = createAudioSource(track->type, track, spec);
    //保护：视频文件可能没有音轨，此时不添加音频源，避免后续混音崩溃
    if (audioSource && audioSource->hasAudio()) {
      jsonComposition->addAudioSource(audioSource);
    } else {
      std::cerr << "No audio track in video, skip audio source, path:" << track->content.path << std::endl;
    }
  }
  return true;
}

namespace tuwen {

// ---------------------------------------------------------------------------
// 漫画视频生成：等价于 src/tuwen_service.cpp 的 main 做的事
//   ① 清洗小说正文（cleanNovelLines）
//   ② 跨进程调用 python 流水线 run_pipeline.py（outputVideo 固定为 true）
//   ③ 产出放在临时目录下的 mp4，返回其路径
// 这里的清洗逻辑与 tuwen_service.cpp 保持一致。
// ---------------------------------------------------------------------------

constexpr double kTuwenParagraphsPerPage = 3.3;  // 每页约 3.3 段
constexpr int kTuwenJobs = 20;                   // 流水线并发数
constexpr const char* kPython = "/usr/bin/python3";

// 解码一个 UTF-8 码点：入参 i 为当前字节下标，返回后 i 指向下一个字符
uint32_t NextCodePoint(const std::string& text, size_t& i) {
    uint32_t code = 0;
    size_t extra = 0;
    unsigned char first = static_cast<unsigned char>(text[i]);
    if (first < 0x80) {
        code = first;
    } else if ((first & 0xE0) == 0xC0) {
        code = first & 0x1FU;
        extra = 1;
    } else if ((first & 0xF0) == 0xE0) {
        code = first & 0x0FU;
        extra = 2;
    } else if ((first & 0xF8) == 0xF0) {
        code = first & 0x07U;
        extra = 3;
    } else {  // 非法首字节，按替换字符处理
        ++i;
        return 0xFFFD;
    }
    ++i;
    for (size_t k = 0; k < extra; ++k) {
        if (i >= text.size()) break;
        unsigned char tail = static_cast<unsigned char>(text[i]);
        if ((tail & 0xC0) != 0x80) break;
        code = (code << 6) | (tail & 0x3FU);
        ++i;
    }
    return code;
}

// 空白字符（空格、制表、回车等）
bool IsBlank(uint32_t code) {
    return code == ' ' || code == '\t' || code == '\r' || code == '\v' || code == '\f' ||
           code == 0x00A0 || code == 0x3000;
}

// 标点符号：中英文标点都算
bool IsPunctuation(uint32_t code) {
    if (code < 0x80) {
        if (code <= 0x20 || code == 0x7F) return false;  // 控制字符 / 空白不是标点
        return !((code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z') ||
                 (code >= 'a' && code <= 'z'));
    }
    if ((code >= 0x3000 && code <= 0x303F) || (code >= 0xFF01 && code <= 0xFF0F) ||
        (code >= 0xFF1A && code <= 0xFF20) || (code >= 0xFF3B && code <= 0xFF40) ||
        (code >= 0xFF5B && code <= 0xFF65)) {
        return true;
    }
    return code == 0x2018 || code == 0x2019 || code == 0x201C || code == 0x201D ||
           code == 0x2026 || code == 0x2014 || code == 0x2013 || code == 0x00B7;
}

// 数字：半角 0-9 与全角 ０-９
bool IsDigit(uint32_t code) {
    return (code >= '0' && code <= '9') || (code >= 0xFF10 && code <= 0xFF19);
}

// 章节号里允许出现的字符：阿拉伯/全角数字 + 中文数字
bool IsChapterNumber(uint32_t code) {
    if (IsDigit(code)) return true;
    switch (code) {
        case 0x4E00:  // 一
        case 0x4E8C:  // 二
        case 0x4E09:  // 三
        case 0x56DB:  // 四
        case 0x4E94:  // 五
        case 0x516D:  // 六
        case 0x4E03:  // 七
        case 0x516B:  // 八
        case 0x4E5D:  // 九
        case 0x5341:  // 十
        case 0x767E:  // 百
        case 0x5343:  // 千
        case 0x4E24:  // 两
        case 0x96F6:  // 零
        case 0x3007:  // 〇
            return true;
        default:
            return false;
    }
}

// 是否是章节标题行：以「第X章」开头
bool IsChapterHeading(const std::string& line) {
    std::vector<uint32_t> codes;
    for (size_t i = 0; i < line.size();) codes.push_back(NextCodePoint(line, i));
    if (codes.size() < 3) return false;
    if (codes.front() != 0x7B2C) return false;  // 必须「第」开头
    size_t k = 1;
    while (k < codes.size() && IsChapterNumber(codes[k])) ++k;
    if (k == 1) return false;                       // 「第」后面必须紧跟数字
    return k < codes.size() && codes[k] == 0x7AE0;  // 数字后面必须紧跟「章」
}

// 裁掉行首尾的空白（含全角空格）
std::string TrimBlanks(const std::string& line) {
    size_t begin = line.size();
    size_t end = 0;
    for (size_t i = 0; i < line.size();) {
        size_t start = i;
        uint32_t code = NextCodePoint(line, i);
        if (!IsBlank(code)) {
            if (begin == line.size()) begin = start;
            end = i;
        }
    }
    if (begin >= end) return std::string();
    return line.substr(begin, end - begin);
}

enum class LineKind { Blank, PunctuationOnly, DigitOnly, ChapterHeading, Normal };

// 判断一行属于哪一类（假定已裁掉行首尾空白）
LineKind ClassifyLine(const std::string& line) {
    bool hasChar = false;
    bool onlyPunctuation = true;
    bool onlyDigit = true;
    for (size_t i = 0; i < line.size();) {
        uint32_t code = NextCodePoint(line, i);
        if (IsBlank(code)) continue;
        hasChar = true;
        if (!IsPunctuation(code)) onlyPunctuation = false;
        if (!IsDigit(code)) onlyDigit = false;
    }
    if (!hasChar) return LineKind::Blank;
    if (IsChapterHeading(line)) return LineKind::ChapterHeading;
    if (onlyPunctuation) return LineKind::PunctuationOnly;
    if (onlyDigit) return LineKind::DigitOnly;
    return LineKind::Normal;
}

// 清洗小说正文：依次丢弃空行、整行只有标点符号的行、整行只有数字的行、章节标题行。
// targetLines 为期望行数：多于它时截断，少于它时原样返回；传负数表示不限制。
// 返回「一行一段」的整段字符串，每行结尾都带一个 '\n'。
std::string cleanNovelLines(const std::string& novel, int targetLines) {
    std::vector<std::string> kept;
    std::string line;
    auto flushLine = [&kept, &line]() {
        std::string trimmed = TrimBlanks(line);
        if (ClassifyLine(trimmed) == LineKind::Normal) {
            kept.push_back(std::move(trimmed));
        }
        line.clear();
    };

    for (char ch : novel) {
        if (ch == '\n' || ch == '\r') {
            flushLine();
        } else {
            line.push_back(ch);
        }
    }
    flushLine();

    if (targetLines >= 0 && static_cast<size_t>(targetLines) < kept.size()) {
        kept.resize(static_cast<size_t>(targetLines));
    }

    std::string result;
    for (const std::string& item : kept) {
        result += item;
        result += '\n';
    }
    return result;
}

// 取当前可执行文件所在目录（macOS 用 dyld 接口，比 argv[0]/cwd 可靠）
std::string tuwenExecutableDir() {
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buf(size);
    if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
    std::error_code ec;
    auto canonical = fs::weakly_canonical(buf.data(), ec);
    return ec ? fs::path(buf.data()).parent_path().string()
              : canonical.parent_path().string();
#else
    return {};
#endif
}

// python 流水线脚本所在目录：依次尝试打包布局 <exeDir>/../python/comic
// 与开发/调试布局 <exeDir>/../../src/python/comic，返回第一个含 run_pipeline.py 的目录。
std::string tuwenPipelineDir(const std::string& style) {
    std::string dir = tuwenExecutableDir();
    if (dir.empty()) return {};
    std::vector<std::string> candidates;
    if (style == "comic") {
      candidates = {
          dir + "/../python/comic",         // 打包后的布局
          dir + "/../../src/python/comic",  // 开发/调试（如 xcodebuild/Debug）布局
      };
    } else if (style == "illustration") {
      candidates = {
          dir + "/../python/illustration",         // 打包后的布局
          dir + "/../../src/python/illustration",  // 开发/调试（如 xcodebuild/Debug）布局
      };
    } else if (style == "plaintext") {
      candidates = {
          dir + "/../python/plaintext",         // 打包后的布局
          dir + "/../../src/python/plaintext",  // 开发/调试（如 xcodebuild/Debug）布局
      };
    }
    for (const auto& c : candidates) {
        if (fs::exists(fs::path(c) / "run_pipeline.py")) {
            return c;
        }
    }
    return "";  //not found
}

// 同步执行子进程（argv 直传，无 shell 转义问题），返回退出码；启动失败返回 -1
int runPythonProcess(const std::string& program, const std::vector<std::string>& args) {
    std::vector<std::string> owned;
    owned.reserve(args.size() + 1);
    owned.push_back(program);
    owned.insert(owned.end(), args.begin(), args.end());
    std::vector<char*> argv;
    argv.reserve(owned.size() + 1);
    for (std::string& s : owned) argv.push_back(const_cast<char*>(s.c_str()));
    argv.push_back(nullptr);

    pid_t pid = 0;
    // 子进程继承父进程的 stdout/stderr 与环境变量
    int rc = ::posix_spawn(&pid, program.c_str(), nullptr, nullptr, argv.data(), environ);
    if (rc != 0) {
        std::cerr << "tuwen: posix_spawn failed(" << rc << "): " << program << std::endl;
        return -1;
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// 生成漫画动画视频：novel 为小说正文，pages 为页数，tmpDir 为外部传入的临时目录。
// 返回值：生成的 mp4 绝对路径；失败返回空字符串。
std::string generateTuwenVideo(const std::string& content, int pages, const std::string style, const std::string& tmpDir) {
    if (content.empty() || pages <= 0 || style.empty() || tmpDir.empty()) {
        std::cerr << "tuwen: empty content/invalid pages/empty style/emptytmpDir, skip video" << std::endl;
        return {};
    }

    // ① 清洗正文（与 tuwen_service.cpp 一致）
    std::string cleaned = cleanNovelLines(content, static_cast<int>(pages * kTuwenParagraphsPerPage));

    // ② 使用外部传入的临时目录，中间文件与产物都放这里
    fs::path tmp(tmpDir);

    // 正文写入临时文件，用 --novel 传路径，避免超长参数与转义问题
    fs::path novelFile = tmp / "novel.txt";
    {
        std::ofstream out(novelFile, std::ios::binary);
        if (!out) {
            std::cerr << "tuwen: cannot write novel file: " << novelFile << std::endl;
            return {};
        }
        out << cleaned;
    }

    // ③ 输出 mp4（放在同一临时目录下）
    fs::path videoFile = tmp / "tuwen.mp4";

    // ④ 跨进程调用 python 流水线：outputVideo 固定为 true（即加上 --output-video）
    const std::string pyDir = tuwenPipelineDir(style);
    if (pyDir.empty()) {
        std::cerr << "tuwen: python pipeline dir not found" << std::endl;
        return {};
    }
    std::cout << "tuwen: run pipeline, pyDir=" << pyDir << ", out=" << videoFile << std::endl;
    std::vector<std::string> args = {
        "-u",                    // 关掉 python 输出缓冲
        pyDir + "/run_pipeline.py",
        "--novel", novelFile.string(),
        "--jobs", std::to_string(kTuwenJobs),
        "--output-video", videoFile.string(),
        "--force",               // 强制重跑，等价于 tuwen_service.cpp 里的 --force
    };
    if (style == "comic") {
        // --pages 只有漫画流水线支持；插画流水的镜头数由小说自然段数决定
        args.push_back("--pages");
        args.push_back(std::to_string(pages));
    }
    int code = runPythonProcess(kPython, args);
    if (code != 0) {
        std::cerr << "tuwen: pipeline failed, exit=" << code << std::endl;
        return {};
    }
    if (!fs::exists(videoFile)) {
        std::cerr << "tuwen: video not produced: " << videoFile << std::endl;
        return {};
    }
    return videoFile.string();
}

}  // namespace tuwen

std::vector<Layer*> createUnderlinedTextRelatedLayers(movie::UnderlinedTextTrack* uTextTrack, const movie::MovieSpec& spec, bool need_bgc) {
  std::vector<Layer*> layers;
  movie::UnderlinedTextContent* content = &uTextTrack->content;
  int width = spec.width;
  int height = spec.height;
  int fontSize = std::round(std::min(width, height) * content->fontSize);
  int leadingInP = std::ceil(content->verticalSpacing * fontSize) + fontSize;     //纵向间距
  int trackingInP = std::ceil(content->horizontalSpacing * fontSize);             //横向间距
  int horiIndentInP = std::round(content->horizontalIndent * fontSize);             //缩进
  horiIndentInP = ((horiIndentInP >> 1) << 1);
  int regionCenterX = std::round(content->location.center_x * width);
  int regionCenterY = std::round(content->location.center_y * height);
  int regionWidth = std::round(content->location.w * width);
  int regionHeight = std::round(content->location.h * height);
  //bgc params
  float bgcLeft = 0.05f;
  float bgcRight = 0.95f;
  float bgcTop = 0.25f;       //tested value
  float bgcBottom = 0.75f;    //tested value
  int bgcMiddleX = std::round(width * (bgcLeft + bgcRight) / 2);
  int bgcMiddleY = std::round(height * (bgcTop + bgcBottom) / 2);

  //create bgc layer(background color), for good looking
  if (need_bgc) {
    //only add underline background color shape layer once, or it will be added multiple times
    if (!content->backgroundColor.empty()) {
      auto c = translateColor(content->backgroundColor);
      auto bgColor = Color{c.r, c.g, c.b};
      auto solidLayer = new SolidLayer();
      solidLayer->id = UniqueID::Next();
      solidLayer->startTime = 0;      //hard code
      solidLayer->duration = TimeToFrame(spec.stories[0].duration, spec.fps);
      solidLayer->transform = Transform2D::MakeDefault().release();
      solidLayer->transform->anchorPoint->value.set(bgcMiddleX, bgcMiddleY);
      solidLayer->transform->position->value.set(bgcMiddleX, bgcMiddleY);
      solidLayer->transform->opacity = new Property<Opacity>(c.a);      //hard code
      solidLayer->timeRemap = new Property<float>(0);      //hard code
      solidLayer->name = "纯色背景";
      //暂时忽略蒙板masks，来年再做
      auto maskData = new MaskData();
      maskData->id = UniqueID::Next();
      auto pathData = std::make_shared<PathData>();
      pathData->moveTo(width * bgcLeft, height * bgcTop);
      pathData->lineTo(width * bgcRight, height * bgcTop);
      pathData->lineTo(width * bgcRight, height * bgcBottom);
      pathData->lineTo(width * bgcLeft, height * bgcBottom);
      pathData->close();  //close will make it a closed path
      
      maskData->maskPath = new Property<PathHandle>(pathData);
      maskData->maskOpacity = new Property<Opacity>(255);      //hard code
      maskData->maskExpansion = new Property<float>(0);      //hard code
      solidLayer->masks.push_back(maskData);

      solidLayer->solidColor = bgColor;
      solidLayer->width = width;
      solidLayer->height = height;
        
      layers.push_back(solidLayer);
    }
  }

  //modify vertical indent
  int sentenceCount = (int)content->sentences.size();
  int visibleWidth = regionWidth - horiIndentInP * 2;
  int visibleHeight = leadingInP * sentenceCount - std::ceil(content->verticalSpacing * fontSize);
  visibleHeight = ((visibleHeight >> 1) << 1);
  if (visibleHeight > regionHeight) {
    std::cerr << "UnderlinedText content is too big to fit in the region" << std::endl;
  }
  int x = regionCenterX - visibleWidth/2;
  int y = regionCenterY - visibleHeight/2;
  for (auto& sentence : content->sentences) {
    //step 1: create text layer
    auto textData = new TextDocument();
    textData->fontSize = fontSize;
    textData->text = sentence.text;
    if (!content->fontFamilyName.empty()) {
      textData->fontFamily = findEnglishFontName(pag::getFileNameWithoutExtension(content->fontFamilyName));     //set by json
    }
    if (!content->textColor.empty()) {
      if (sentence.begin_time < 2000) {
        std::cout << "use orange highlight for underline text" << std::endl;
        textData->fillColor = Color{230, 59, 0};      //first paragraph's color is orange
        textData->fillAlpha = 255;
        //textData->fillColor = Color{255, 248, 8};   //lime
      } else {
        auto c = translateColor(content->textColor);
        textData->fillColor = Color{c.r, c.g, c.b};
        textData->fillAlpha = c.a;
      }
    }
    textData->justification = pag::ParagraphJustification::CenterJustify;   //hard code
    textData->tracking = std::max(std::min((int)std::round(trackingInP * 1000.0f / fontSize), 1000), 0);
    textData->firstBaseLine = 0;   //hardcode

    auto textLayer = new TextLayer();
    textLayer->id = UniqueID::Next();
    textLayer->startTime = TimeToFrame(uTextTrack->lifetime.begin_time, spec.fps);
    textLayer->duration = LifetimeToFrameDuration(uTextTrack->lifetime, spec.fps);
    textLayer->transform = Transform2D::MakeDefault().release();
    textLayer->transform->anchorPoint->value.set(0, 0); //hard code
    //use "GetLines" in TextRenderer.cpp to get the precise text lines
    auto [_, textBounds] = pag::GetLines(textData, nullptr);
    int sentenceRectWidth = (int)std::ceil(textBounds.width());
    sentenceRectWidth = ((sentenceRectWidth >> 1) << 1);
    int sentenceRectHeight = fontSize;
    sentenceRectHeight = ((sentenceRectHeight >> 1) << 1);
    textLayer->transform->position->value.set(x + sentenceRectWidth/2, y + sentenceRectHeight/2);
    textLayer->timeRemap = new Property<float>(0);      //hard code
    textLayer->sourceText = new Property<TextDocumentHandle>(pag::TextDocumentHandle(textData));

    layers.push_back(textLayer);

    //step 2: create shape layer as 画线
    auto lineLayer = new ShapeLayer();
    lineLayer->id = UniqueID::Next();
    lineLayer->startTime = TimeToFrame(sentence.begin_time, spec.fps);
    lineLayer->duration = TimeToFrame(sentence.end_time, spec.fps) - TimeToFrame(sentence.begin_time, spec.fps);
    lineLayer->transform = Transform2D::MakeDefault().release();
    lineLayer->transform->anchorPoint->value.set(0, 0);                //hard code
    lineLayer->transform->position->value.set(0, 0);
    lineLayer->timeRemap = new Property<float>(0);                     //hard code
    lineLayer->name = "文字划线";
    auto shapeElement = new ShapeGroupElement();
    shapeElement->transform = new ShapeTransform();
    shapeElement->transform->anchorPoint = new Property<Point>(pag::Point::Make(0, 0));      //hard code
    shapeElement->transform->position = new Property<Point>(pag::Point::Make(0, 0));         //hard code
    shapeElement->transform->scale = new Property<Point>(pag::Point::Make(1, 1));            //hard code
    shapeElement->transform->skew = new Property<float>(0);             //hard code
    shapeElement->transform->skewAxis = new Property<float>(0);         //hard code
    shapeElement->transform->rotation = new Property<float>(0);         //hard code
    shapeElement->transform->opacity = new Property<Opacity>(255);      //hard code
    //划线是从哪里到哪里
    auto shapePathElement = new ShapePathElement();
    auto pathData = std::make_shared<PathData>();
    pathData->moveTo(x, y + fontSize);
    pathData->lineTo(x + sentenceRectWidth, y + fontSize);
    pathData->close();  //close will make it a closed path
    shapePathElement->shapePath = new Property<PathHandle>(pathData);
    shapeElement->elements.push_back(shapePathElement);
    //通过trim path做动画
    std::vector<Keyframe<float>*> keyframes = {};
    auto trimPathsElement = new TrimPathsElement();
    trimPathsElement->start = new Property<float>(0);           //hard code
    auto keyFrame = new SingleEaseKeyframe<float>();
    keyFrame->startTime = lineLayer->startTime;
    keyFrame->endTime = lineLayer->startTime + lineLayer->duration;
    keyFrame->startValue = 0.0f;          //hard code
    keyFrame->endValue = 0.5f;  //zzy, it's wired, it should be 1.0f, but the moving effect is abnormal. Then I tried, and find 0.5 is a good value
    keyFrame->interpolationType = KeyframeInterpolationType::Linear;  //hard code
    keyframes.push_back(keyFrame);
    trimPathsElement->end = new AnimatableProperty<float>(keyframes);
    trimPathsElement->offset = new Property<float>(0);           //hard code
    shapeElement->elements.push_back(trimPathsElement);
    //划线的静态属性
    auto strokeElement = new StrokeElement();
    strokeElement->color = new Property<pag::Color>(pag::Red);                  //hard code
    strokeElement->opacity = new Property<Opacity>(255);                        //hard code
    strokeElement->miterLimit = new Property<float>(4);                         //hard code
    strokeElement->dashOffset = new Property<float>(0);                         //hard code
    strokeElement->strokeWidth = new Property<float>(8);                        //划线宽度
    strokeElement->dashes.push_back(new Property<float>(10));                   //虚线密度
    shapeElement->elements.push_back(strokeElement);

    lineLayer->contents.push_back(shapeElement);
    layers.push_back(lineLayer);
    
    y += leadingInP;
  }

  return layers;
}

std::vector<std::string> preProcessArticleText(movie::ArticleTrack* articleTrack, [[maybe_unused]]int fontSize, [[maybe_unused]]int tracking, [[maybe_unused]]int boxWidth) {
  std::string new_text = articleTrack->content.text;
  //删除英文空格
  new_text.erase(std::remove(new_text.begin(), new_text.end(), ' '), new_text.end());

  //根据换行拆分
  auto texts = pag::splitStringByNewline(new_text);

  //如果一个段落长度过长，插入换行符
  bool supportAutoChangeLine = true;
  if (supportAutoChangeLine) {
    const int charCapacityOfLine = std::ceil(boxWidth / (fontSize + tracking));
    const int maxLinesPerParagraph = 3;
    auto ite = texts.begin();
    while (ite != texts.end()) {
      auto text = *ite;
      std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
      std::u32string unicodeStr = converter.from_bytes(text);
      // std::cout << "preProcessArticleText, text:" << text << std::endl;
      if ((int)unicodeStr.length() > charCapacityOfLine * maxLinesPerParagraph) {
        ite = texts.erase(ite);   //erase the current and get iterator of the next to it
        //insert "end-line" to the text, and call splitStringByNewline
        int pos = 0;
        int lastPos = 0;
        // std::cout << "preProcessArticleText, text too long" << std::endl;
        while (pos < (int)unicodeStr.length()) {
          if (pag::isEndLinePunctuation(unicodeStr[pos]) && pos - lastPos >= charCapacityOfLine * maxLinesPerParagraph) {
            //protect: 后面还有文字（中文或英文）
            bool insertEndLine = false;
            int nextPos = pos + 1;
            while (nextPos < (int)unicodeStr.length()) {
              if (pag::isRealChar(unicodeStr[nextPos])) {
                //检测后面还有没有“后引号，后书名号，后大小括号”等等
                bool closingQuoteFollowed = false;
                int nextNextPos = nextPos + 1;
                while (nextNextPos < (int)unicodeStr.length()) {
                  if (pag::isOpeningPunctuation(unicodeStr[nextNextPos])) {
                    closingQuoteFollowed = false;
                    break;
                  } else if (pag::isClosingPunctuation(unicodeStr[nextNextPos])) {
                    closingQuoteFollowed = true;
                    break;
                  }
                  nextNextPos ++;
                }
                //if there is real char after that and no closing quote followed, we can insert EndLine
                if (closingQuoteFollowed == false) {
                  insertEndLine = true;
                }
                break;  //OK to break, no need to search more
              }
              nextPos++;
            }
            if (insertEndLine) {
              pos = nextPos;
              unicodeStr.insert(pos, 1, U'\n');
              lastPos = pos;
              std::cout << "preProcessArticleText, insert end-line at pos:" << pos << " of text:" << text << std::endl;
            }
          }
          pos ++;
        }
        auto sp_texts = pag::splitStringByNewline(converter.to_bytes(unicodeStr));
        // std::cout << "preProcessArticleText, insert split texts, size:" << sp_texts.size() << std::endl;
        ite = texts.insert(ite, sp_texts.begin(), sp_texts.end());  //insert before the next text
        for (int i=0; i<(int)sp_texts.size()-1; i++) {
          ite++;
        }
      }
      ite ++;
    }
  }
  
  return texts;
}

void prepareArticleTrack(movie::Story* story, movie::ArticleTrack* articleTrack, int width, int height) {
  //ab test some params
  // articleTrack->content.verticalVisibleScope.top = 0.05;
  // articleTrack->content.verticalVisibleScope.bottom = 0.95;
  // articleTrack->content.verticalVisibleScope.indent = 1.0;
  // articleTrack->content.horizontalVisibleScope.indent = 0.6;    //former 2.3
  // articleTrack->content.horizontalSpacing = 0.08;   //former 0.05
  // articleTrack->content.speed = 0.07;     //former 0.05
  // printf("prepareArticleTrack, AB test some params\n");

  int fontSize = std::round(std::min(width, height) * articleTrack->content.fontSize);
  int leading = std::ceil(articleTrack->content.verticalSpacing * fontSize) + fontSize;
  int tracking = std::ceil(articleTrack->content.horizontalSpacing * fontSize);
  int boxWidth = std::round(width * (articleTrack->content.horizontalVisibleScope.right - articleTrack->content.horizontalVisibleScope.left));
  boxWidth -= std::round(articleTrack->content.horizontalVisibleScope.indent * fontSize) * 2;
  boxWidth = boxWidth - boxWidth % (fontSize+tracking);
  
  //step 1: pro-process text and output an array of texts
  std::cout << "prepareArticleTrack, pre-process text" << std::endl;
  auto texts = preProcessArticleText(articleTrack, fontSize, tracking, boxWidth);

  //step 2: generate each paragraph
  for (auto& t : texts) {
    auto p = generateParagraph(articleTrack->content.fontFamilyName, t, fontSize, leading/*纵向*/, tracking/*横向*/, boxWidth, articleTrack->content.indented);
    articleTrack->content.paragraphs.push_back(p);
  }

  //step 3: handle other variables
  bool search4BGI = (articleTrack->content.backgroundColor == "auto");
#if defined(__linux__) || defined(__APPLE__) && defined(__MACH__)
  search4BGI = true;
#endif
  if (search4BGI) {
    //search the possible background image
    std::cout << "prepareArticleTrack, searching for background image" << std::endl;
    for (auto& track : story->tracks) {
      if (track->type == "image") {
        auto imageTrack = static_cast<movie::ImageTrack*>(track);
        auto location = imageTrack->content.location;
        if (
            (std::abs(location.center_x - 0.5f) < 0.01f && std::abs(location.center_y - 0.5f) < 0.01f) &&
            (std::abs(location.w - 1.0f) < 0.01f && std::abs(location.h - 1.0f) < 0.01f) &&
            imageTrack->zorder < articleTrack->zorder
        ) {
          //find the possible background image
          articleTrack->content._bgcImageUrl = imageTrack->content.path;
          std::cout << "prepareArticleTrack, got cha:" << imageTrack->content.path << std::endl;
          break;
        } else {
          std::cout << "prepareArticleTrack, pass it:" << imageTrack->content.path 
            << ", center_x:" << location.center_x << ", center_y:" << location.center_y 
            << ", w:" << location.w << ", h:" << location.h << ", zorder:" << imageTrack->zorder << std::endl;
        }
      }
    }
  }

  // //step 4: do some random things
  // float speedThred = articleTrack->content.speed * 0.1;
  // float speedOffset = (pag::get_random_int(50, 100) / 100.0f) * speedThred;
  // articleTrack->content.speed += speedOffset;
  // std::cout << "prepareArticleTrack, speed offset:" << speedOffset << std::endl;
}

void prepareAllTracks(movie::Story* story, int width, int height, [[maybe_unused]]float fps, const std::string& tmpDir) {
  printf("prepareAllTracks, duration:%d\n", story->duration);

  int tbdDuration = 0;
  bool underlineText = false;
  for (auto& track : story->tracks) {
    if (track->type == "article") {
      //check if article track exists
      auto articleTrack = static_cast<movie::ArticleTrack*>(track);
      prepareArticleTrack(story, articleTrack, width, height);
      tbdDuration = getArticleDuration(articleTrack, width, height);
      if (story->duration > 0) {
        //this is the case of preview, cut the article duration to preview duration
        tbdDuration = std::min(tbdDuration, story->duration);
      }
      printf("article duration:%d\n", tbdDuration);
    } else if (track->type == "tuwenVideo") {
      auto tuwenVideoTrack = static_cast<movie::TuwenVideoTrack*>(track);
      movie::TuwenContent* content = &tuwenVideoTrack->content;
      if (content->outputVideo) {
        // 生成临时目录下的漫画动画视频（正文/页数来自 track content，临时目录由外部传入）
        std::string videoPath = tuwen::generateTuwenVideo(content->text, content->pages, content->style, tmpDir);
        if (videoPath.empty()) {
          continue;
        }
        std::cout << "tuwen: video generated at " << videoPath << std::endl;
        //手动创建video track
        pag::FFFormatUtil util(videoPath);
        auto videoTrack = new movie::VideoTrack();
        videoTrack->type = "video";
        videoTrack->zorder = track->zorder;
        videoTrack->lifetime.begin_time = 0;
        videoTrack->lifetime.end_time = videoTrack->lifetime.begin_time + util.durationMS();
        videoTrack->content.path = videoPath;
        videoTrack->content.mixVolume = MIN_VOLUME;
        videoTrack->content.cutFrom = 0;
        videoTrack->content.loop = false;
        videoTrack->content.speed = 1.0;
        videoTrack->content.removeGreen = false;
        videoTrack->content.location.w = 1;
        videoTrack->content.location.h = 1;
        videoTrack->content.location.center_x = 0.5;
        videoTrack->content.location.center_y = 0.5;

        //原地替换：先释放旧的 tuwenVideoTrack，再替换成刚建好的 videoTrack（避免内存泄漏）
        delete tuwenVideoTrack;
        track = videoTrack;

        tbdDuration = videoTrack->lifetime.end_time - videoTrack->lifetime.begin_time;
        if (story->duration > 0) {
          //this is the case of preview, cut the article duration to preview duration
          tbdDuration = std::min(tbdDuration, story->duration);
        }
        printf("tuwen video duration:%d\n", tbdDuration);
      }

    } else if (track->type == "subtitle") {
      //align timestamp, ensure no gap between two sentences
      auto subtitleTrack = static_cast<movie::SubtitleTrack*>(track);
      auto& sentences = subtitleTrack->content.sentences;
      for (int i=0; i<(int)sentences.size(); i++) {
        if (i < (int)sentences.size()-1) {
          sentences[i].end_time = sentences[i+1].begin_time;
        }
      }
    } else if (track->type == "video") {
      if (((movie::VideoTrack*)track)->content.effect == "anti-watermark") {
      }
    } else if (track->type == "underlinetext") {
      underlineText = true;
    }
  }

  //article case: modify lifetime and duration
  if (tbdDuration > 0) {
    int totalDuration = tbdDuration;
    for (auto& track : story->tracks) {
      //rewrite all track's lifetime
      track->lifetime.begin_time = 0;
      track->lifetime.end_time = tbdDuration;
      // The code is going to add tail video to article or tuwen, but it is ugly and buggy
      if (track->type == "video") {
        auto videoTrack = static_cast<movie::VideoTrack*>(track);
        //init video to get its duration
        if (videoTrack->content.init(tmpDir) == 0 && videoTrack->content.duration() != tbdDuration) {
          //make the video at the end of article
          track->lifetime.begin_time = tbdDuration;
          track->lifetime.end_time = tbdDuration + videoTrack->content.duration();
          //add video duration
          totalDuration = tbdDuration + videoTrack->content.duration();
        }
      }
    }
    story->duration = totalDuration;
  }

  //underline text case: detect text color
  if (underlineText) {
    for (auto& track : story->tracks) {
      if (track->type == "image") {
        auto imageTrack = static_cast<movie::ImageTrack*>(track);
        auto location = imageTrack->content.location;
        if (
            (std::abs(location.center_x - 0.5f) < 0.01f && std::abs(location.center_y - 0.5f) < 0.01f) &&
            (std::abs(location.w - 1.0f) < 0.01f && std::abs(location.h - 1.0f) < 0.01f)
        ) {
          //find the possible background image
          std::string textColor;
          std::string backgroundColor;
          if (movie::analyzeTextColor(imageTrack->content.path, textColor, backgroundColor)) {
            for (auto& track : story->tracks) {
              if (track->type == "underlinetext") {
                auto underlineTextTrack = static_cast<movie::UnderlinedTextTrack*>(track);
                if (underlineTextTrack->content.textColor == "auto") {
                  underlineTextTrack->content.textColor = textColor;
                  underlineTextTrack->content.backgroundColor = backgroundColor;
                }
              }
            }
          } else {
            std::cerr << "分析背景图颜色失败" << std::endl;
          }
          break;
        }
      }
    }
  }

  //check duration of all tracks
  for (auto& t : story->tracks) {
    t->lifetime.end_time = std::min(t->lifetime.end_time, story->duration);
  }

  //remove tracks with zero duration
  story->tracks.erase(std::remove_if(story->tracks.begin(), story->tracks.end(), [](movie::Track* t) { return t->lifetime.end_time <= t->lifetime.begin_time; }), story->tracks.end());

  //sort tracks by zorder
  std::sort(story->tracks.begin(), story->tracks.end(), [](const auto& a, const auto& b) {
      return a->zorder < b->zorder;
  });
}

std::shared_ptr<JSONComposition> JSONComposition::Load(const std::string& json_str, std::string tmp_dir, const std::function<void(int)>& progressCB) {
    printf("JSONComposition::Load\n");
    json nmjson = json::parse(json_str);
    movie::Movie movie = nmjson.get<movie::Movie>();
    if (movie.video.stories.size() != 1) {
      std::cerr << "Error: only support one story" << std::endl;
      return nullptr;
    }
    movie::Story* story = &movie.video.stories[0];
    
    //临时目录由调用方创建并负责清理：库不再自建，否则每次 Load（空参）都会漏一个目录
    if (tmp_dir.empty()) {
      std::cerr << "Error: tmp_dir is empty; create a temp dir and pass it in" << std::endl;
      return nullptr;
    }
    std::string tmpDir = tmp_dir;
    printf("customer tmp dir: %s\n", tmpDir.c_str());
    bool need_underline_bgc = true;   //it is a urgly variable for adding underline background color shape layer 

    //prepare all tracks for rendering(including article tracks and water mark)
    prepareAllTracks(story, movie.video.width, movie.video.height, movie.video.fps, tmpDir);

    //last check
    if (story->duration == 0) {
      std::cerr << "Error: story duration is zero" << std::endl;
      return nullptr;
    }
    printf("JSONComposition::Load, json to movie\n");
    if (progressCB) {
      progressCB(0);
    }

    auto vecComposition = new VectorComposition();
    vecComposition->id = UniqueID::Next();
    vecComposition->width = movie.video.width;
    vecComposition->height = movie.video.height;
    vecComposition->duration = TimeToFrame(story->duration, movie.video.fps);   //set by json
    vecComposition->frameRate = movie.video.fps;           //set by json
    vecComposition->backgroundColor = {0, 0, 0};     //hard code

    //create JSONComposition
    auto preComposeLayer = PreComposeLayer::Wrap(vecComposition).release();
    auto jsonComposition = std::shared_ptr<JSONComposition>(new JSONComposition(preComposeLayer));
    jsonComposition->_vectorComposition = vecComposition;
    jsonComposition->rootLocker = std::make_shared<std::mutex>();
    jsonComposition->_videoEncodeBitrateKPBS = movie.video.fileSizeLimit > 0 ? movie.video.fileSizeLimit*8 / story->duration : 0;   //set by json

    //zzy, 收集 story 级的转场动画（独立于 track 的时间线事件）
    {
      auto fps = movie.video.fps;
      for (auto& transition : story->videoTransitions) {
        if (transition.duration <= 0) {
          continue;
        }
        //转场窗口以 time 为中心：[time - duration/2, time + duration/2]，单位毫秒
        //注意：这里的时间必须是 int，才能匹配本文件的 TimeToFrame(int, float)（毫秒语义），
        //否则会落到 TimeUtil.h 的 TimeToFrame(int64_t, double)（微秒语义）。
        int centerTime = transition.time;                   //ms
        int halfDuration = transition.duration / 2;         //ms
        int beginTime = std::max(0, centerTime - halfDuration);
        int finishTime = std::min(story->duration, centerTime + halfDuration);
        if (finishTime <= beginTime) {
          continue;
        }
        JSONComposition::VideoTransitionSpec spec;
        spec.startFrame = TimeToFrame(beginTime, fps);
        spec.endFrame = TimeToFrame(finishTime, fps);
        spec.effect = transition.effect;
        if (spec.endFrame <= spec.startFrame) {
          continue;
        }
        jsonComposition->_videoTransitions.push_back(spec);
      }
      //按起始帧排序，并保证同一时刻只保留一个转场
      std::sort(jsonComposition->_videoTransitions.begin(), jsonComposition->_videoTransitions.end(),
                [](const JSONComposition::VideoTransitionSpec& a,
                   const JSONComposition::VideoTransitionSpec& b) {
                  return a.startFrame < b.startFrame;
                });
      std::vector<JSONComposition::VideoTransitionSpec> nonOverlapping = {};
      for (auto& spec : jsonComposition->_videoTransitions) {
        if (!nonOverlapping.empty() && spec.startFrame < nonOverlapping.back().endFrame) {
          continue;
        }
        nonOverlapping.push_back(spec);
      }
      jsonComposition->_videoTransitions = std::move(nonOverlapping);
    }
    
    //check the track type
    for (auto& t : story->tracks) {
        if (t->type == "article") {
            jsonComposition->_isArticleType = true;
            break;
        } else if (t->type == "underlinetext") {
            jsonComposition->_isUnderlineTextType = true;
            break;
        } else if (t->type == "video") {
            auto track = static_cast<movie::VideoTrack*>(t);
            if (track->content.effect.empty() == false) {
                jsonComposition->_isDeepCopy = true;
                break;
            }
        }
    }

    //add track to PAGLayer one by one
    int tCount = 0;
    for (auto& t : story->tracks) {
        if (t->type == "video") {
            //create video PAGComposition and add to JSONComposition
            auto track = static_cast<movie::VideoTrack*>(t);
            if (!addVideoTrackLayers(track, movie.video, tmpDir, vecComposition, jsonComposition)) {
              return nullptr;
            }
        } else if (t->type == "gif") {
            //auto track = static_cast<movie::GifTrack*>(t);
            //printf("gif track, path:%s\n", track->content.path.c_str());
        } else if (t->type == "voice") {
            auto track = static_cast<movie::VoiceTrack*>(t);
            if (track->content.init(tmpDir) < 0) {
              std::cerr << "Error initializing voice track, path:" << track->content.path << std::endl;
              return nullptr;
            }
            //printf("voice track, path:%s\n", track->content.path.c_str());
            //add audio source
            if (track->content.mixVolume > MIN_VOLUME) {
              auto audioSource = createAudioSource(t->type, track , movie.video);
              //保护：文件可能没有音轨，此时不添加音频源，避免后续混音崩溃
              if (audioSource && audioSource->hasAudio()) {
                jsonComposition->addAudioSource(audioSource);
              } else {
                std::cerr << "No audio track in " << t->type << ", skip audio source, path:" << track->content.path << std::endl;
              }
            }
        } else if (t->type == "music") {
            auto track = static_cast<movie::MusicTrack*>(t);
            if (track->content.init(tmpDir) < 0) {
              std::cerr << "Error initializing music track, path:" << track->content.path << std::endl;
              return nullptr;
            }
            //printf("music track, path:%s\n", track->content.path.c_str());
            //add audio source
            if (track->content.mixVolume > MIN_VOLUME) {
              auto audioSource = createAudioSource(t->type, track , movie.video);
              //保护：文件可能没有音轨，此时不添加音频源，避免后续混音崩溃
              if (audioSource && audioSource->hasAudio()) {
                jsonComposition->addAudioSource(audioSource);
              } else {
                std::cerr << "No audio track in " << t->type << ", skip audio source, path:" << track->content.path << std::endl;
              }
            }
        } else if (t->type == "image") {
            auto track = static_cast<movie::ImageTrack*>(t);
            if (track->content.init(tmpDir) < 0) {
              std::cerr << "Error initializing image track, path:" << track->content.path << std::endl;
              continue; //we can ignore image download fail(e.g. the anti-watermark image may not exist)
            }
            //printf("image track, path:%s\n", track->content.path.c_str());
            fitLocation(track->content.location, track->content.width(), track->content.height(), movie.video.width, movie.video.height);
            auto layer = createImageLayer(track, movie.video);
            vecComposition->layers.push_back(layer);
            auto pagImageLayer = std::make_shared<PAGImageLayer>(nullptr, layer);
            //zzy, must set frame rate in case of null PAGFile
            pagImageLayer->setFrameRate(movie.video.fps); 
            jsonComposition->addLayer(pagImageLayer);
        } else if (t->type == "title") {
            auto track = static_cast<movie::TitleTrack*>(t);
            //printf("title track, text:%s\n", track->content.text.c_str());
            auto textLayers = createTextLayers(track, movie.video);
            for (auto layer : textLayers) {
              vecComposition->layers.push_back(layer);
              auto pagTextLayer = std::make_shared<PAGTextLayer>(nullptr, layer);
              //zzy, must set frame rate in case of null PAGFile
              pagTextLayer->setFrameRate(movie.video.fps); 
              jsonComposition->addLayer(pagTextLayer);
            }
        } else if (t->type == "subtitle") {
            auto track = static_cast<movie::SubtitleTrack*>(t);
            //printf("subtitle track, count:%zu\n", track->content.sentences.size());
            auto textLayers = createTextLayers(track, movie.video);
            for (auto layer : textLayers) {
              vecComposition->layers.push_back(layer);
              auto pagTextLayer = std::make_shared<PAGTextLayer>(nullptr, layer);
              //zzy, must set frame rate in case of null PAGFile
              pagTextLayer->setFrameRate(movie.video.fps); 
              jsonComposition->addLayer(pagTextLayer);
            }
        } else if (t->type == "article") {
            auto track = static_cast<movie::ArticleTrack*>(t);
            if (track->content.init(tmpDir) < 0) {
              std::cerr << "Error initializing article track" << std::endl;
              return nullptr;
            }
            //printf("article track, paragraph count:%zu\n", track->content.paragraphs.size());
            auto layers = createArticleRelatedLayers(track, movie.video);
            for (auto layer : layers) {
              vecComposition->layers.push_back(layer);
              if (layer->type() == LayerType::Text) {
                auto pagTextLayer = std::make_shared<PAGTextLayer>(nullptr, (TextLayer*)layer);
                //zzy, must set frame rate in case of null PAGFile
                pagTextLayer->setFrameRate(movie.video.fps);
                if (layer->trackMatteLayer) {
                  //shape layer as track matte
                  pagTextLayer->_trackMatteLayer = std::make_shared<PAGShapeLayer>(nullptr, (ShapeLayer*)layer->trackMatteLayer);
                  pagTextLayer->_trackMatteLayer->weakThis = pagTextLayer->_trackMatteLayer;
                  pagTextLayer->_trackMatteLayer->trackMatteOwner = pagTextLayer.get();
                  pagTextLayer->_trackMatteLayer->setFrameRate(movie.video.fps);
                }
                jsonComposition->addLayer(pagTextLayer);
              } else if (layer->type() == LayerType::Solid) {
                auto pagSolidLayer = std::make_shared<PAGSolidLayer>(nullptr, (SolidLayer*)layer);
                //zzy, must set frame rate in case of null PAGFile
                pagSolidLayer->setFrameRate(movie.video.fps); 
                jsonComposition->addLayer(pagSolidLayer);
              } else if (layer->type() == LayerType::Shape) {
                auto pagShapeLayer = std::make_shared<PAGShapeLayer>(nullptr, (ShapeLayer*)layer);
                //zzy, must set frame rate in case of null PAGFile
                pagShapeLayer->setFrameRate(movie.video.fps);
                jsonComposition->addLayer(pagShapeLayer);
              }
            }
        } else if (t->type == "underlinetext") {
          auto track = static_cast<movie::UnderlinedTextTrack*>(t);
          if (track->content.init(tmpDir) < 0) {
            std::cerr << "Error initializing article track" << std::endl;
            return nullptr;
          }
          auto layers = createUnderlinedTextRelatedLayers(track, movie.video, need_underline_bgc);
          for (auto layer : layers) {
            vecComposition->layers.push_back(layer);
            if (layer->type() == LayerType::Text) {
              auto pagTextLayer = std::make_shared<PAGTextLayer>(nullptr, (TextLayer*)layer);
              //zzy, must set frame rate in case of null PAGFile
              pagTextLayer->setFrameRate(movie.video.fps);
              jsonComposition->addLayer(pagTextLayer);
            } else if (layer->type() == LayerType::Solid) {
              auto pagSolidLayer = std::make_shared<PAGSolidLayer>(nullptr, (SolidLayer*)layer);
              //zzy, must set frame rate in case of null PAGFile
              pagSolidLayer->setFrameRate(movie.video.fps); 
              jsonComposition->addLayer(pagSolidLayer);
            } else if (layer->type() == LayerType::Shape) {
              auto pagShapeLayer = std::make_shared<PAGShapeLayer>(nullptr, (ShapeLayer*)layer);
              //zzy, must set frame rate in case of null PAGFile
              pagShapeLayer->setFrameRate(movie.video.fps);
              jsonComposition->addLayer(pagShapeLayer);
            }
          }
          need_underline_bgc = false;
        } else if (t->type == "tuwenVideo") {
          //it should be replaced by video track, no need to handle here
        }
        if (progressCB) {
          progressCB(tCount++ * 100 / story->tracks.size());
        }
    }

    //update static time range, I am not sure if it is necessary
    if (!vecComposition->staticTimeRangeUpdated) {
      vecComposition->updateStaticTimeRanges();
      vecComposition->staticTimeRangeUpdated = true;
    }
    
    //zzy, must not do this in destructor of story, because the destructor is called by nlohmann::json ahead of time
    //zzy, "Destroy" is a function like "destructor", but it is invoked by user
    movie.Destroy();

    if (progressCB) {
      progressCB(100);
    }

    return jsonComposition;
}

std::shared_ptr<JSONComposition> JSONComposition::LoadTest(const std::string& json) {
  //pass the process of parsing json file
  printf("JSONComposition::LoadTest, json:%s", json.c_str());

  
  const std::vector<std::string> tokens = pag::splitStringBy(json, ";");
//  FFAudioReader::test(tokens[0], tokens[3]);

 
  //example 1: one image
  std::string imagePath = tokens[1].c_str();   //set by json
  auto imageWidth = TEST_IMAGE_WIDTH;                 //set by json
  auto imageHeight = TEST_IMAGE_HEIGHT;                //set by json
  auto imageLayer = new ImageLayer();
  imageLayer->id = UniqueID::Next();
  imageLayer->name = "image1";           //set by json
  imageLayer->startTime = 0;              //set by json
  imageLayer->duration = TEST_DURATION;   //set by json
  imageLayer->transform = Transform2D::MakeDefault().release();
  imageLayer->transform->anchorPoint->value.set(imageWidth/2, imageHeight/2);   //set by json
  imageLayer->transform->position->value.set(TEST_COMPOSITION_WIDTH/2, TEST_COMPOSITION_HEIGHT/2 + 100);    //set by json
    {
      //hard code animation: scale
      auto keyFrame1 = new SingleEaseKeyframe<pag::Point>();
      keyFrame1->startTime = 0;            //set by json 
      keyFrame1->endTime = TEST_DURATION;   //set by json
      keyFrame1->startValue = pag::Point::Make(1.0f, 1.0f);   //set by json
      keyFrame1->endValue = pag::Point::Make(0.3f, 0.3f);   //set by json
      keyFrame1->interpolationType = KeyframeInterpolationType::Linear;  //hard code
      std::vector<Keyframe<pag::Point>*> keyframes = {};
      keyframes.push_back(keyFrame1);
      //release former scale property
      if (imageLayer->transform->scale) {
        delete imageLayer->transform->scale;
      }
      imageLayer->transform->scale = new AnimatableProperty<pag::Point>(keyframes);
    }
    {
      //hard code animation: transparency
      auto keyFrame2 = new SingleEaseKeyframe<pag::Opacity>();
      keyFrame2->startTime = 0;            //set by json 
      keyFrame2->endTime = TEST_DURATION;   //set by json
      keyFrame2->startValue = 128;   //set by json
      keyFrame2->endValue = 255;   //set by json
      keyFrame2->interpolationType = KeyframeInterpolationType::Linear;  //hard code
      std::vector<Keyframe<pag::Opacity>*> keyframes = {};
      keyframes.push_back(keyFrame2);
      //release former scale property
      if (imageLayer->transform->opacity) {
        delete imageLayer->transform->opacity;
      }
      imageLayer->transform->opacity = new AnimatableProperty<pag::Opacity>(keyframes);
    }
  imageLayer->timeRemap = new Property<float>(0);      //hard code
  imageLayer->imageBytes = new ImageBytes();
  imageLayer->imageBytes->id = UniqueID::Next();
  imageLayer->imageBytes->width = imageWidth;
  imageLayer->imageBytes->height = imageHeight;
  imageLayer->imageBytes->fileBytes = ByteData::FromPath(imagePath).release();
  assert(imageLayer->imageBytes->fileBytes != nullptr);

  //example 2: one text
  auto textLayer = new TextLayer();
  textLayer->id = UniqueID::Next();
  textLayer->startTime = 0;              //set by json
  textLayer->duration = TEST_DURATION;   //set by json
  textLayer->transform = Transform2D::MakeDefault().release();
  textLayer->transform->position->value.set(TEST_COMPOSITION_WIDTH/2, TEST_COMPOSITION_HEIGHT/2);    //set by json
  textLayer->timeRemap = new Property<float>(0);      //hard code
  auto textData = new TextDocument();
  textData->text = "d你好呀，世界";     //set by json
//  textData->fontFamily = "Heiti SC";     //set by json
//  textData->fontStyle = "Regular";     //set by json
  textData->fontSize = 100;     //set by json
  textData->fillColor = pag::Red;   //set by json
  textData->applyStroke = true;   //hard code
  textData->strokeColor = pag::Green;   //set by json
  textData->strokeWidth = 1;     //set by json
  textData->justification = pag::ParagraphJustification::CenterJustify;   //hard code
  textLayer->sourceText = new Property<TextDocumentHandle>(pag::TextDocumentHandle(textData));
    {
      // hard code animation
      TextAnimator* animator = new TextAnimator();
      //create TextRangeSelector
      auto selector1 = new TextRangeSelector();
      auto keyFrame1 = new SingleEaseKeyframe<pag::Percent>();
      keyFrame1->startTime = 0;            //set by json 
      keyFrame1->endTime = TEST_DURATION;   //set by json
      keyFrame1->startValue = 0.0f;       //set by json
      keyFrame1->endValue = 1.0f;       //set by json
      keyFrame1->interpolationType = KeyframeInterpolationType::Linear;  //hard code
      std::vector<Keyframe<pag::Percent>*> keyframes = {};
      keyframes.push_back(keyFrame1);
      selector1->start = new AnimatableProperty<pag::Percent>(keyframes);
      selector1->end = new Property<pag::Percent>(1.0f);   //hard code
      selector1->offset = new Property<float>(0.0f);   //hard code
      selector1->units = pag::TextRangeSelectorUnits::Percentage;   //hard code
      selector1->basedOn = pag::TextSelectorBasedOn::Characters;   //hard code
      selector1->shape = pag::TextRangeSelectorShape::Square;   //hard code
      selector1->mode = new Property<pag::Enum>(1);   //hard code, 1 is pag::TextSelectorMode::Add
      selector1->amount = new Property<pag::Percent>(1.0f);   //hard code
      selector1->smoothness = new Property<pag::Percent>(1.0f);   //hard code
      selector1->easeHigh = new Property<pag::Percent>(0.0f);   //hard code
      selector1->easeLow = new Property<pag::Percent>(0.0f);   //hard code
      selector1->randomizeOrder = false;   //hard code
      selector1->randomSeed = new Property<uint16_t>(0);   //hard code
      animator->selectors.push_back(selector1);
      //create TextAnimatorTypographyProperties
      auto typographyProperties = new TextAnimatorTypographyProperties();
      typographyProperties->scale = new Property<pag::Point>(pag::Point::Make(2.0f, 2.0f));   //set by json
      typographyProperties->opacity = new Property<pag::Opacity>(0);    //set by json, 0 is total transparent
      animator->typographyProperties = typographyProperties;
      //add animator to textLayer
      textLayer->animators.push_back(animator);
    }

  //example 3: one video
  auto vidComposition = new VideoComposition();
  vidComposition->id = UniqueID::Next();
  vidComposition->width = TEST_COMPOSITION_WIDTH;                    //set by json
  vidComposition->height = TEST_COMPOSITION_HEIGHT;                   //set by json
  vidComposition->duration = TEST_DURATION;       //set by json
  vidComposition->frameRate = TEST_FPS;           //set by json
  vidComposition->backgroundColor = {0, 0, 0};     //hard code
  auto videoSequence = ReadVideoSequenceFromFile(tokens[2], 0, TEST_DURATION, "");
  // TimeRange range = {0, TEST_DURATION - 1};      //set by json, the range is probably not same as video composition
  // videoSequence->staticTimeRanges.push_back(range);
  videoSequence->composition = vidComposition;
  vidComposition->sequences.push_back(videoSequence);
  // if (!vidComposition->staticTimeRangeUpdated) {
  //   vidComposition->updateStaticTimeRanges();
  //   vidComposition->staticTimeRangeUpdated = true;
  // }
  auto vidPreComposeLayer = new PreComposeLayer();
  vidPreComposeLayer->id = UniqueID::Next();
  vidPreComposeLayer->startTime = 30;              //set by json
  vidPreComposeLayer->compositionStartTime = vidPreComposeLayer->startTime;
  vidPreComposeLayer->duration = TEST_DURATION;   //set by json
  vidPreComposeLayer->transform = Transform2D::MakeDefault().release();
//  auto videoWidth = vidComposition->sequences[0]->getVideoWidth();
//  auto videoHeight = vidComposition->sequences[0]->getVideoHeight();
  vidPreComposeLayer->transform->anchorPoint->value.set(TEST_COMPOSITION_WIDTH/2, TEST_COMPOSITION_HEIGHT/2);   //set by json
  vidPreComposeLayer->transform->position->value.set(TEST_COMPOSITION_WIDTH/2, TEST_COMPOSITION_HEIGHT/2);    //set by json
  vidPreComposeLayer->timeRemap = new Property<float>(0);      //hard code
  vidPreComposeLayer->composition = vidComposition;
    
  
  //hard code the composition part
  auto vecComposition = new VectorComposition();
  vecComposition->id = UniqueID::Next();
  vecComposition->width = TEST_COMPOSITION_WIDTH;                    //set by json
  vecComposition->height = TEST_COMPOSITION_HEIGHT;                   //set by json
  vecComposition->duration = TEST_DURATION;       //set by json
  vecComposition->frameRate = TEST_FPS;           //set by json
  vecComposition->backgroundColor = {0, 0, 0};     //hard code

  //add layer to vectorComposition
  vecComposition->layers.push_back(vidPreComposeLayer);
  vecComposition->layers.push_back(imageLayer);
  vecComposition->layers.push_back(textLayer);

  //update static time range, I am not sure if it is necessary
  if (!vecComposition->staticTimeRangeUpdated) {
    vecComposition->updateStaticTimeRanges();
    vecComposition->staticTimeRangeUpdated = true;
  }
  

  //create corresponding pag layer
  auto pagImageLayer = std::make_shared<PAGImageLayer>(nullptr, imageLayer);
  pagImageLayer->setFrameRate(TEST_FPS);  //zzy, must set frame rate in case of null PAGFile
  auto pagTextLayer = std::make_shared<PAGTextLayer>(nullptr, textLayer);
  pagTextLayer->setFrameRate(TEST_FPS);  //zzy, must set frame rate in case of null PAGFile
  auto pagVideoLayer = std::make_shared<PAGComposition>(nullptr, vidPreComposeLayer);


  //create JSONComposition
  auto preComposeLayer = PreComposeLayer::Wrap(vecComposition).release();
  auto jsonComposition = std::shared_ptr<JSONComposition>(new JSONComposition(preComposeLayer));
  jsonComposition->rootLocker = std::make_shared<std::mutex>();

  //add layer to pag composition
  jsonComposition->addLayer(pagVideoLayer);
  jsonComposition->addLayer(pagImageLayer);
  jsonComposition->addLayer(pagTextLayer);

  //add audio source
  auto audioSource = std::make_shared<PAGAudioSource>(tokens[2], AudioSourceType::Voice);
  audioSource->setStartFrame(0);
  audioSource->setDuration(TEST_DURATION);
  jsonComposition->addAudioSource(audioSource);

  auto musicSource = std::make_shared<PAGAudioSource>(tokens[0], AudioSourceType::Bgm);
  musicSource->setStartFrame(0);
  musicSource->setDuration(TEST_DURATION);
  jsonComposition->addAudioSource(musicSource);

  return jsonComposition;
}


JSONComposition::JSONComposition(PreComposeLayer* layer)
  : PAGComposition(nullptr, layer) {

}

JSONComposition::~JSONComposition() {
  if (_vectorComposition) {
    delete _vectorComposition;
    _vectorComposition = nullptr;
  }
  std::cout << "JSONComposition destructor" << std::endl;
}

int JSONComposition::videoEncodeBitrateKPBS() const {
  return _videoEncodeBitrateKPBS;
}

int JSONComposition::isSimpleComposition() const {
  return _vectorComposition->layers.size() < 20;
}

bool JSONComposition::isArticleType() const {
  return _isArticleType;
}

bool JSONComposition::isUnderlineTextType() const {
  return _isUnderlineTextType;
}

bool JSONComposition::isDeepCopy() const {
  return _isDeepCopy;
}

void JSONComposition::draw(Recorder* recorder) {
  std::shared_ptr<Modifier> modifier = nullptr;
  if (!_videoTransitions.empty()) {
    auto frame = static_cast<int>(contentFrame);
    for (size_t i = 0; i < _videoTransitions.size(); i++) {
      auto& spec = _videoTransitions[i];
      if (frame < spec.startFrame || frame >= spec.endFrame) {
        continue;
      }
      if (_activeTransitionIndex != static_cast<int>(i) || frame < _lastTransitionFrame) {
        // 进入新的转场窗口或时间回退，重新创建缓存以便重新冻结旧画面 A。
        _transitionCache = std::make_shared<TransitionFrameCache>();
        _activeTransitionIndex = static_cast<int>(i);
      }
      _lastTransitionFrame = frame;
      auto total = static_cast<float>(spec.endFrame - spec.startFrame);
      auto progress = static_cast<float>(frame - spec.startFrame) / total;
      modifier = Modifier::MakeTransition(spec.effect, _transitionCache, progress);
      break;
    }
    if (modifier == nullptr) {
      _activeTransitionIndex = -1;
      _transitionCache = nullptr;
      _lastTransitionFrame = -1;
    }
  }
  if (modifier != nullptr) {
    recorder->saveLayer(modifier);
  }
  PAGComposition::draw(recorder);
  if (modifier != nullptr) {
    recorder->restore();
  }
}


}  // namespace pag
