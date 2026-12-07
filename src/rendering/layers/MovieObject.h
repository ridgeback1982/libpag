#pragma once

#include "nlohmann/json.hpp"
#include "pag/defines.h"
using json = nlohmann::json;


namespace movie {

    //zzy, 分析背景图颜色并返回推荐的文字颜色：暗背景用白字，亮背景用黑字
    //url 为远端地址时会先下载到临时目录再分析，取色失败时返回默认白字
    PAG_API int analyzeTextColor(const std::string& url, std::string& textColor, std::string& backgroundColor);

    //zzy, twin-copy：最小视频衍生方案。音频与视频均不重新编码，只重写 mp4 容器层，
    //先探测源素材的 mux 特征，再随机选取与源不同的目标值（brand/faststart/timescale/创建时间等），
    //既保证输出与源的文件层结构不同，又使同一源多次调用产生的 mux 层略有差异。
    //srcUrl 为远端地址时先下载到 tmpDir，dstPath 为输出 mp4 路径。成功返回 0。
    PAG_API int remuxTwinCopy(const std::string& srcUrl, const std::string& tmpDir, const std::string& dstPath);

    class Location {
    public:
        float w = 0;
        float h = 0;
        float center_x = 0;
        float center_y = 0;
        std::string fitMode = "";       //"fill", "center-contain", "right-top-contain"
        //Location(float w, float h, float center_x, float center_y, const std::string& fitMode) : w(w), h(h), center_x(center_x), center_y(center_y), fitMode(fitMode) {}
        static void from_json(const json& j, Location& l) {
            if (j.contains("w"))
                j.at("w").get_to(l.w);
            if (j.contains("h"))
                j.at("h").get_to(l.h);
            j.at("center_x").get_to(l.center_x);
            j.at("center_y").get_to(l.center_y);
            if (j.contains("fitMode"))
                j.at("fitMode").get_to(l.fitMode);
        }
        static void to_json(json& j, const Location& l) {
            j = {{"w", l.w}, {"h", l.h}, {"center_x", l.center_x}, {"center_y", l.center_y}};
            if (!l.fitMode.empty())
                j["fitMode"] = l.fitMode;
        }
    };
    static void from_json(const json& j, Location& l) {
        Location::from_json(j, l);
    }
    static void to_json(json& j, const Location& l) {
        Location::to_json(j, l);
    }

    class VideoContent {
    public:
        std::string path;
        Location location;
        int mixVolume = 0;
        bool removeGreen = false;
        bool loop = false;
        float speed = 1.0f;
        int cutFrom = 0;
        int cutTo = -1;
        std::string effect;
        static void from_json(const json& j, VideoContent& v) {
            j.at("path").get_to(v.path);
            j.at("location").get_to(v.location);
            if (j.contains("mixVolume"))
                j.at("mixVolume").get_to(v.mixVolume);
            if (j.contains("removeGreen"))
                j.at("removeGreen").get_to(v.removeGreen);
            if (j.contains("loop"))
                j.at("loop").get_to(v.loop);
            if (j.contains("speed"))
                j.at("speed").get_to(v.speed);
            if (j.contains("cutFrom") && j.at("cutFrom").is_number())
                j.at("cutFrom").get_to(v.cutFrom);
            if (j.contains("cutTo") && j.at("cutTo").is_number())
                j.at("cutTo").get_to(v.cutTo);
            if (j.contains("effect"))
                j.at("effect").get_to(v.effect);
        }
        static void to_json(json& j, const VideoContent& v) {
            j = {{"path", v.path}, {"location", v.location}, {"mixVolume", v.mixVolume}, {"removeGreen", v.removeGreen}, {"loop", v.loop}, {"speed", v.speed}, {"cutFrom", v.cutFrom}};
            if (v.cutTo >= 0)
                j["cutTo"] = v.cutTo;
            if (!v.effect.empty())
                j["effect"] = v.effect;
        }

        int init(const std::string& tmpDir);
        int width() const { return _width; }
        int height() const { return _height; }
        int fps() const { return _fps; }
        int duration() const { return _duration; }
        std::string localPath() const { return _localPath; }
    private:
        int _width = 0;
        int _height = 0;
        int _fps = 0;
        int _duration = 0;
        std::string _localPath;
    };
    void from_json(const json& j, VideoContent& v) {
        VideoContent::from_json(j, v);
    }
    void to_json(json& j, const VideoContent& v) {
        VideoContent::to_json(j, v);
    }

    class AudioContent {
    public:
        std::string path;
        int mixVolume = 0;
        bool loop = false;
        float speed = 1.0f;
        int cutFrom = 0;
        int cutTo = -1;
        bool enhance = false;
        static void from_json(const json& j, AudioContent& a) {
            j.at("path").get_to(a.path);
            if (j.contains("mixVolume"))
                j.at("mixVolume").get_to(a.mixVolume);
            if (j.contains("loop"))
                j.at("loop").get_to(a.loop);
            if (j.contains("speed"))
                j.at("speed").get_to(a.speed);
            if (j.contains("cutFrom") && j.at("cutFrom").is_number())
                j.at("cutFrom").get_to(a.cutFrom);
            if (j.contains("cutTo") && j.at("cutTo").is_number())
                j.at("cutTo").get_to(a.cutTo);
            if (j.contains("enhance"))
                j.at("enhance").get_to(a.enhance);
        }
        static void to_json(json& j, const AudioContent& a) {
            j = {{"path", a.path}, {"mixVolume", a.mixVolume}, {"loop", a.loop}, {"speed", a.speed}, {"cutFrom", a.cutFrom}, {"enhance", a.enhance}};
            if (a.cutTo >= 0)
                j["cutTo"] = a.cutTo;
        }

        int init(const std::string& tmpDir);
        std::string localPath() const { return _localPath; }
    private:
        std::string _localPath;
    };
    void from_json(const json& j, AudioContent& a) {
        AudioContent::from_json(j, a);
    }
    void to_json(json& j, const AudioContent& a) {  
        AudioContent::to_json(j, a);
    }

    class Sentence {
    public:
        std::string text;
        int begin_time = 0;
        int end_time = 0;
        static void from_json(const json& j, Sentence& s) {
            j.at("text").get_to(s.text);
            j.at("begin_time").get_to(s.begin_time);
            j.at("end_time").get_to(s.end_time);
        }
        static void to_json(json& j, const Sentence& s) {
            j = {{"text", s.text}, {"begin_time", s.begin_time}, {"end_time", s.end_time}};
        }
    };
    void from_json(const json& j, Sentence& s) {
        Sentence::from_json(j, s);
    }
    void to_json(json& j, const Sentence& s) {
        Sentence::to_json(j, s);
    }

    class TitileContent {
    public:
        std::vector<Sentence> sentences;    //case of subtitle
        std::string text;                   //case of title
        Location location;
        float fontSize = 0.0f;
        std::string fontFamilyName;
        std::string textColor;
        std::string stroke;
        static void from_json(const json& j, TitileContent& t) {
            if (j.contains("sentences"))
                j.at("sentences").get_to(t.sentences);
            if (j.contains("text"))
                j.at("text").get_to(t.text);
            j.at("location").get_to(t.location);
            if (j.contains("fontSize"))
                j.at("fontSize").get_to(t.fontSize);
            if (j.contains("fontFamilyName"))
                j.at("fontFamilyName").get_to(t.fontFamilyName);
            if (j.contains("textColor"))
                j.at("textColor").get_to(t.textColor);
            if (j.contains("stroke"))
                j.at("stroke").get_to(t.stroke);
        }
        static void to_json(json& j, const TitileContent& t) {
            j = {{"location", t.location}, {"fontSize", t.fontSize}, {"fontFamilyName", t.fontFamilyName}, {"textColor", t.textColor}, {"stroke", t.stroke}};
            if (t.sentences.size())
                j["sentences"] = t.sentences;
            if (!t.text.empty())
                j["text"] = t.text;
        }
            
    };
    void from_json(const json& j, TitileContent& t) {
        TitileContent::from_json(j, t);
    }
    void to_json(json& j, const TitileContent& t) {
        TitileContent::to_json(j, t);
    }

    class ImageContent {
    public:
        std::string path;
        Location location;
        static void from_json(const json& j, ImageContent& i) {
            j.at("path").get_to(i.path);
            j.at("location").get_to(i.location);
        }
        static void to_json(json& j, const ImageContent& i) {
            j = {{"path", i.path}, {"location", i.location}};
        }

        int init(const std::string& tmpDir);
        int width() const { return _width; }
        int height() const { return _height; }
        std::string localPath() const { return _localPath; }

    private:
        int _width = 0;
        int _height = 0;
        std::string _localPath;
    };
    void from_json(const json& j, ImageContent& i) {
        ImageContent::from_json(j, i);
    }
    void to_json(json& j, const ImageContent& i) {
        ImageContent::to_json(j, i);
    }

    class VerticalScope {
    public:
        float top = 0.1;        //in video size
        float bottom = 0.9;
        float indent = 0.0;     //in font size
        static void from_json(const json& j, VerticalScope& v) {
            j.at("top").get_to(v.top);
            j.at("bottom").get_to(v.bottom);
            if (j.contains("indent"))
                j.at("indent").get_to(v.indent);
        }
        static void to_json(json& j, const VerticalScope& v) {
            j = {{"top", v.top}, {"bottom", v.bottom}, {"indent", v.indent}};
        }
    };
    static void from_json(const json& j, VerticalScope& v) {
        VerticalScope::from_json(j, v);
    }
    static void to_json(json& j, const VerticalScope& v) {
        VerticalScope::to_json(j, v);
    }

    class HorizontalScope {
    public:
        float left = 0.1;       //in video size
        float right = 0.9;
        float indent = 0.0;     //in font size
        static void from_json(const json& j, HorizontalScope& h) {
            j.at("left").get_to(h.left);
            j.at("right").get_to(h.right);
            if (j.contains("indent"))
                j.at("indent").get_to(h.indent);
        }
        static void to_json(json& j, const HorizontalScope& h) {
            j = {{"left", h.left}, {"right", h.right}, {"indent", h.indent}};            
        }
    };
    static void from_json(const json& j, HorizontalScope& h) {
        HorizontalScope::from_json(j, h);
    }
    static void to_json(json& j, const HorizontalScope& h) {
        HorizontalScope::to_json(j, h);
    }

    class ArticleParagraph {
    public:
        std::string text;
        int heightInP = 0;
    };
    
    class ArticleContent {
    public:
        std::string text;
        VerticalScope verticalVisibleScope;         //垂直方向可见区域
        HorizontalScope horizontalVisibleScope;     //水平方向可见区域
        float verticalSpacing = 0.0f;       //0.0 - 5.0, times of fontSize
        float horizontalSpacing = 0.0f;     //0.0 - 1.0, times of fontSize
        float paragraphSpacing = 0.0f;      //0.0 - 5.0, times of fontSize
        float startPosition = 0.5f;         //0.0 - 1.0, times of height(e.g. 1280), 0 is bottom, 1 is top
        float speed = 0.1f;                 //0.0 - 1.0, times of height(e.g. 1280) per second
        bool indented = true;               //indented(缩进) or not
        int freezeBeginTime = 0;               //milli-seconds; 0 means no freeze
        int freezeEndTime = 0;                 //milli-seconds; 0 means no freeze
        float fontSize = 0.05f;
        std::string fontFamilyName;
        std::string textColor;
        std::string stroke;
        std::string backgroundColor;            //if not specified, bgc is transparent
        std::string backgroundShape = "rectangle";  //rectangle, round-rectangle, hexagon
        bool enableHighLight = true;
        static void from_json(const json& j, ArticleContent& a) {
            j.at("text").get_to(a.text);
            if (j.contains("verticalVisibleScope"))
                j.at("verticalVisibleScope").get_to(a.verticalVisibleScope);
            if (j.contains("horizontalVisibleScope"))
                j.at("horizontalVisibleScope").get_to(a.horizontalVisibleScope);
            if (j.contains("verticalSpacing"))
                j.at("verticalSpacing").get_to(a.verticalSpacing);
            if (j.contains("horizontalSpacing"))
                j.at("horizontalSpacing").get_to(a.horizontalSpacing);
            if (j.contains("paragraphSpacing"))
                j.at("paragraphSpacing").get_to(a.paragraphSpacing);
            if (j.contains("startPosition"))
                j.at("startPosition").get_to(a.startPosition);
            if (j.contains("speed"))
                j.at("speed").get_to(a.speed);
            if (j.contains("indented"))
                j.at("indented").get_to(a.indented);
            if (j.contains("freezeBeginTime"))
                j.at("freezeBeginTime").get_to(a.freezeBeginTime);
            if (j.contains("freezeEndTime"))
                j.at("freezeEndTime").get_to(a.freezeEndTime);
            if (j.contains("fontSize"))
                j.at("fontSize").get_to(a.fontSize);
            if (j.contains("fontFamilyName"))
                j.at("fontFamilyName").get_to(a.fontFamilyName);
            if (j.contains("textColor"))
                j.at("textColor").get_to(a.textColor);
            if (j.contains("stroke"))
                j.at("stroke").get_to(a.stroke);
            if (j.contains("backgroundColor"))
                j.at("backgroundColor").get_to(a.backgroundColor);
            if (j.contains("backgroundShape"))
                j.at("backgroundShape").get_to(a.backgroundShape);
        }
        static void to_json(json& j, const ArticleContent& a) {
            j = {{"text", a.text}, {"verticalVisibleScope", a.verticalVisibleScope}, {"horizontalVisibleScope", a.horizontalVisibleScope}, 
                {"verticalSpacing", a.verticalSpacing}, {"horizontalSpacing", a.horizontalSpacing}, {"paragraphSpacing", a.paragraphSpacing}, 
                {"startPosition", a.startPosition}, {"speed", a.speed}, {"indented", a.indented}, {"freezeBeginTime", a.freezeBeginTime}, 
                {"freezeEndTime", a.freezeEndTime}, {"fontSize", a.fontSize}, {"fontFamilyName", a.fontFamilyName}, {"textColor", a.textColor}, 
                {"backgroundColor", a.backgroundColor}, {"backgroundShape", a.backgroundShape}};
            if (!a.stroke.empty())
                j["stroke"] = a.stroke;
        }

        int init(const std::string& tmpDir);

        std::vector<ArticleParagraph> paragraphs;
        std::string _bgcImageUrl;   //if backgroundColor specified, bgcFromImage is ignored
    protected:
        
    };
    void from_json(const json& j, ArticleContent& a) {
        ArticleContent::from_json(j, a);
    }
    void to_json(json& j, const ArticleContent& a) {
        ArticleContent::to_json(j, a);        
    }

    class TuwenContent {
    public:
        std::string text;
        int pages = 30;     // default pages per comic
        bool outputVideo = false;
        std::string style = "comic";    //comic 漫画；illustration 插图；plaintext 纯文字
        static void from_json(const json& j, TuwenContent& c) {
            j.at("text").get_to(c.text);
            if (j.contains("pages"))
                j.at("pages").get_to(c.pages);
            if (j.contains("style"))
                j.at("style").get_to(c.style);
            if (j.contains("outputVideo"))
                j.at("outputVideo").get_to(c.outputVideo);
        }
        static void to_json(json& j, const TuwenContent& c) {
            j = {{"text", c.text}, {"pages", c.pages}, {"outputVideo", c.outputVideo}, {"style", c.style}};
        }
    };
    void from_json(const json& j, TuwenContent& c) {
        TuwenContent::from_json(j, c);
    }
    void to_json(json& j, const TuwenContent& c) {
        TuwenContent::to_json(j, c);
    }

    class UnderlinedTextContent {
    public:
        std::vector<Sentence> sentences;
        Location location;
        float fontSize = 0.05f;
        std::string fontFamilyName;
        std::string textColor = "rgb(0,0,0)";
        std::string backgroundColor = "rgba(255,255,255,0.8)";  //default value
        float horizontalIndent = 0.5f;           //0.0 - 1.0, times of fontSize
        float verticalSpacing = 0.75f;           //0.0 - 1.0, times of fontSize
        float horizontalSpacing = 0.05f;         //0.0 - 1.0, times of fontSize
        static void from_json(const json& j, UnderlinedTextContent& f) {
            j.at("sentences").get_to(f.sentences);
            j.at("location").get_to(f.location);
            if (j.contains("fontSize"))
                j.at("fontSize").get_to(f.fontSize);
            if (j.contains("fontFamilyName"))
                j.at("fontFamilyName").get_to(f.fontFamilyName);
            if (j.contains("textColor"))
                j.at("textColor").get_to(f.textColor);
            if (j.contains("horizontalIndent"))
                j.at("horizontalIndent").get_to(f.horizontalIndent);
            if (j.contains("verticalSpacing"))
                j.at("verticalSpacing").get_to(f.verticalSpacing);
            if (j.contains("horizontalSpacing"))
                j.at("horizontalSpacing").get_to(f.horizontalSpacing);
            if (j.contains("backgroundColor"))
                j.at("backgroundColor").get_to(f.backgroundColor);
        }
        static void to_json(json& j, const UnderlinedTextContent& f) {
            j = {{"sentences", f.sentences}, {"location", f.location}, {"fontSize", f.fontSize}, {"fontFamilyName", f.fontFamilyName}, {"textColor", f.textColor}, 
                 {"horizontalIndent", f.horizontalIndent}, {"verticalSpacing", f.verticalSpacing}, {"horizontalSpacing", f.horizontalSpacing}, {"backgroundColor", f.backgroundColor}};
        }

        int init(const std::string& tmpDir);
        ~UnderlinedTextContent() {
        }
    };
    void from_json(const json& j, UnderlinedTextContent& f) {
        UnderlinedTextContent::from_json(j, f);
    }
    void to_json(json& j, const UnderlinedTextContent& f) {
        UnderlinedTextContent::to_json(j, f);
    }

    class LifeTime {
    public:
        int begin_time = 0;
        int end_time = 0;
        static void from_json(const json& j, LifeTime& l) {
            if (j.contains("end_time"))
                j.at("begin_time").get_to(l.begin_time);
            if (j.contains("end_time"))
                j.at("end_time").get_to(l.end_time);
        }
        static void to_json(json& j, const LifeTime& l) {
            j = {{"begin_time", l.begin_time}, {"end_time", l.end_time}};
        }
    };
    void from_json(const json& j, LifeTime& l) {
        LifeTime::from_json(j, l);
    }
    void to_json(json& j, const LifeTime& l) {
        LifeTime::to_json(j, l);
    }
    
    class Track {
    public:
        std::string type;
        LifeTime lifetime;
        int zorder = 0;
        static void from_json(const json& j, Track& t) {
            j.at("type").get_to(t.type);
            if (j.contains("lifetime"))
                j.at("lifetime").get_to(t.lifetime);
            if (j.contains("zorder"))
                j.at("zorder").get_to(t.zorder);
        }
        static void to_json(json& j, const Track& t) {
            j = {{"type", t.type}, {"zorder", t.zorder}};
            if (t.lifetime.end_time > 0)
                j["lifetime"] = t.lifetime;
        }
    };
    void from_json(const json& j, Track& t) {
        Track::from_json(j, t);
    }
    void to_json(json& j, const Track& t) {
        Track::to_json(j, t);
    }

    class VideoTrack : public Track {
    public:
        VideoContent content;
        static void from_json(const json& j, VideoTrack& v) {
            Track::from_json(j, v);
            j.at("content").get_to(v.content);
        }
        static void to_json(json& j, const VideoTrack& v) {
            Track::to_json(j, v);
            j["content"] = v.content;
        }
    };
    void from_json(const json& j, VideoTrack& v) {
        VideoTrack::from_json(j, v);
    }
    void to_json(json& j, const VideoTrack& v) {
        VideoTrack::to_json(j, v);
    }

    class GifTrack : public Track {
    public:
        VideoContent content;
        static void from_json(const json& j, GifTrack& g) {
            Track::from_json(j, g);
            j.at("content").get_to(g.content);
        }
        static void to_json(json& j, const GifTrack& g) {
            Track::to_json(j, g);
            j["content"] = g.content;
        }
    };
    void from_json(const json& j, GifTrack& g) {
        GifTrack::from_json(j, g);
    }
    void to_json(json& j, const GifTrack& g) {
        GifTrack::to_json(j, g);
    }

    class MusicTrack : public Track {
    public:
        AudioContent content;
        static void from_json(const json& j, MusicTrack& m) {
            Track::from_json(j, m);
            j.at("content").get_to(m.content);
        }
        static void to_json(json& j, const MusicTrack& m) {
            Track::to_json(j, m);
            j["content"] = m.content;
        }
    };
    void from_json(const json& j, MusicTrack& m) {
        MusicTrack::from_json(j, m);
    }
    void to_json(json& j, const MusicTrack& m) {
        MusicTrack::to_json(j, m);
    }

    class VoiceTrack : public Track {
    public:
        AudioContent content;
        static void from_json(const json& j, VoiceTrack& v) {
            Track::from_json(j, v);
            j.at("content").get_to(v.content);
        }
        static void to_json(json& j, const VoiceTrack& v) {
            Track::to_json(j, v);
            j["content"] = v.content;
        }
    };
    void from_json(const json& j, VoiceTrack& v) {
        VoiceTrack::from_json(j, v);
    }
    void to_json(json& j, const VoiceTrack& v) {
        VoiceTrack::to_json(j, v);
    }

    class ImageTrack : public Track {
    public:
        ImageContent content;
        static void from_json(const json& j, ImageTrack& i) {
            Track::from_json(j, i);
            j.at("content").get_to(i.content);
        }
        static void to_json(json& j, const ImageTrack& i) {
            Track::to_json(j, i);
            j["content"] = i.content;
        }
    };
    void from_json(const json& j, ImageTrack& i) {
        ImageTrack::from_json(j, i);
    }
    void to_json(json& j, const ImageTrack& i) {
        ImageTrack::to_json(j, i);
    }

    class TitleTrack : public Track {
    public:
        TitileContent content;
        static void from_json(const json& j, TitleTrack& t) {
            Track::from_json(j, t);
            j.at("content").get_to(t.content);
        }
        static void to_json(json& j, const TitleTrack& t) {
            Track::to_json(j, t);
            j["content"] = t.content;
        }
    };
    void from_json(const json& j, TitleTrack& t) {
        TitleTrack::from_json(j, t);
    }
    void to_json(json& j, const TitleTrack& t) {
        TitleTrack::to_json(j, t);
    }

    class SubtitleTrack : public Track {
    public:
        TitileContent content;
        static void from_json(const json& j, SubtitleTrack& s) {
            Track::from_json(j, s);
            j.at("content").get_to(s.content);
        }
        static void to_json(json& j, const SubtitleTrack& s) {
            Track::to_json(j, s);
            j["content"] = s.content;
        }
    };
    void from_json(const json& j, SubtitleTrack& s) {
        SubtitleTrack::from_json(j, s);
    }
    void to_json(json& j, const SubtitleTrack& s) {
        SubtitleTrack::to_json(j, s);
    }

    class ArticleTrack : public Track {
    public:
        ArticleContent content;
        static void from_json(const json& j, ArticleTrack& a) {
            Track::from_json(j, a);
            j.at("content").get_to(a.content);
        }
        static void to_json(json& j, const ArticleTrack& a) {
            Track::to_json(j, a);
            j["content"] = a.content;
        }
    };
    void from_json(const json& j, ArticleTrack& a) {
        ArticleTrack::from_json(j, a);
    }
    void to_json(json& j, const ArticleTrack& a) {
        ArticleTrack::to_json(j, a);
    }

    class TuwenVideoTrack : public Track {
    public:
        TuwenContent content;
        static void from_json(const json& j, TuwenVideoTrack& c) {
            Track::from_json(j, c);
            j.at("content").get_to(c.content);
        }
        static void to_json(json& j, const TuwenVideoTrack& c) {
            Track::to_json(j, c);
            j["content"] = c.content;
        }
    };
    void from_json(const json& j, TuwenVideoTrack& c) {
        TuwenVideoTrack::from_json(j, c);
    }
    void to_json(json& j, const TuwenVideoTrack& c) {
        TuwenVideoTrack::to_json(j, c);
    }

    //zzy, 转场动画描述：属于整条 story 的独立时间线事件，与具体 track 无关
    class VideoTransition {
    public:
        int time = 0;       //转场中心时间点，单位毫秒
        int duration = 0;   //转场时长，单位毫秒
        std::string effect;      //特效名，具体 GLSL 实现由渲染层决定
        static void from_json(const json& j, VideoTransition& v) {
            if (j.contains("time"))
                j.at("time").get_to(v.time);
            if (j.contains("duration"))
                j.at("duration").get_to(v.duration);
            if (j.contains("effect"))
                j.at("effect").get_to(v.effect);
        }
        static void to_json(json& j, const VideoTransition& v) {
            j = {{"time", v.time}, {"duration", v.duration}, {"effect", v.effect}};
        }
    };
    void from_json(const json& j, VideoTransition& v) {
        VideoTransition::from_json(j, v);
    }
    void to_json(json& j, const VideoTransition& v) {
        VideoTransition::to_json(j, v);
    }

    class UnderlinedTextTrack : public Track {
    public:
        UnderlinedTextContent content;
        static void from_json(const json& j, UnderlinedTextTrack& f) {
            Track::from_json(j, f);
            j.at("content").get_to(f.content);
        }
        static void to_json(json& j, const UnderlinedTextTrack& f) {
            Track::to_json(j, f);
            j["content"] = f.content;
        }
    };
    void from_json(const json& j, UnderlinedTextTrack& f) {
        UnderlinedTextTrack::from_json(j, f);
    }
    void to_json(json& j, const UnderlinedTextTrack& f) {
        UnderlinedTextTrack::to_json(j, f);
    }

    ///////////////////////////////////////
    class Story {
    public:
        int duration = 0;
        std::vector<Track*> tracks;
        std::vector<VideoTransition> videoTransitions;   //zzy, 整条 story 的转场动画列表
        static void from_json(const json& j, Story& s) {
            //j.at("tracks").get_to(s.tracks);
            for (auto& jtrack : j.at("tracks")) {
                if (jtrack.at("type").get<std::string>() == "video") {
                    auto t = new VideoTrack();
                    VideoTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else if (jtrack.at("type").get<std::string>() == "gif") {
                    auto t = new GifTrack();
                    GifTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else if (jtrack.at("type").get<std::string>() == "music") {
                    auto t = new MusicTrack();
                    MusicTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else if (jtrack.at("type").get<std::string>() == "voice") {
                    auto t = new VoiceTrack();
                    VoiceTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else if (jtrack.at("type").get<std::string>() == "image") {
                    auto t = new ImageTrack();
                    ImageTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else if (jtrack.at("type").get<std::string>() == "title") {
                    auto t = new TitleTrack();
                    TitleTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else if (jtrack.at("type").get<std::string>() == "subtitle") {
                    auto t = new SubtitleTrack();
                    SubtitleTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else if (jtrack.at("type").get<std::string>() == "article") {
                    auto t = new ArticleTrack();
                    ArticleTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else if (jtrack.at("type").get<std::string>() == "tuwenVideo") {
                    auto t = new TuwenVideoTrack();
                    TuwenVideoTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else if (jtrack.at("type").get<std::string>() == "underlinetext") {
                    auto t = new UnderlinedTextTrack();
                    UnderlinedTextTrack::from_json(jtrack, *t);
                    s.tracks.push_back(t);
                } else {

                }
            }
            if (j.contains("duration"))
                j.at("duration").get_to(s.duration);
            if (j.contains("videoTransitions"))
                j.at("videoTransitions").get_to(s.videoTransitions);
        }

        static void to_json(json& j, const Story& s) {
            if (s.duration > 0)
                j["duration"] = s.duration;
            if (!s.videoTransitions.empty())
                j["videoTransitions"] = s.videoTransitions;
            auto tracks = json::array();
            for (auto& t : s.tracks) {
                if (t->type == "video") {
                    auto jtrack = json::object();
                    VideoTrack::to_json(jtrack, *static_cast<VideoTrack*>(t));
                    tracks.push_back(jtrack);
                } else if (t->type == "gif") {
                    auto jtrack = json::object();
                    GifTrack::to_json(jtrack, *static_cast<GifTrack*>(t));
                    tracks.push_back(jtrack);
                } else if (t->type == "music") {
                    auto jtrack = json::object();
                    MusicTrack::to_json(jtrack, *static_cast<MusicTrack*>(t));
                    tracks.push_back(jtrack);
                } else if (t->type == "voice") {
                    auto jtrack = json::object();
                    VoiceTrack::to_json(jtrack, *static_cast<VoiceTrack*>(t));
                    tracks.push_back(jtrack);
                } else if (t->type == "image") {
                    auto jtrack = json::object();
                    ImageTrack::to_json(jtrack, *static_cast<ImageTrack*>(t));
                    tracks.push_back(jtrack);
                } else if (t->type == "title") {
                    auto jtrack = json::object();
                    TitleTrack::to_json(jtrack, *static_cast<TitleTrack*>(t));
                    tracks.push_back(jtrack);
                } else if (t->type == "subtitle") {
                    auto jtrack = json::object();
                    SubtitleTrack::to_json(jtrack, *static_cast<SubtitleTrack*>(t));
                    tracks.push_back(jtrack);
                } else if (t->type == "article") {
                    auto jtrack = json::object();
                    ArticleTrack::to_json(jtrack, *static_cast<ArticleTrack*>(t));
                    tracks.push_back(jtrack);
                } else if (t->type == "tuwenVideo") {
                    auto jtrack = json::object();
                    TuwenVideoTrack::to_json(jtrack, *static_cast<TuwenVideoTrack*>(t));
                    tracks.push_back(jtrack);
                } else if (t->type == "underlinetext") {
                    auto jtrack = json::object();
                    UnderlinedTextTrack::to_json(jtrack, *static_cast<UnderlinedTextTrack*>(t));
                    tracks.push_back(jtrack);
                } else {
                }
            }
            j["tracks"] = tracks;
        }

        void Destroy() {
            duration = 0;
            videoTransitions.clear();
            for (auto& t : tracks) {
                if (t) {
                    delete t;
                    t = nullptr;
                }
            }
            tracks.clear();
        }
    };
    void from_json(const json& j, Story& s) {
        Story::from_json(j, s);
    }
    void to_json(json& j, const Story& s) {
        Story::to_json(j, s);
    }

    class MovieSpec {
    public:
        int width = 0;
        int height = 0;
        int fps = 0;
        int fileSizeLimit = 0;
        std::vector<Story> stories;

        static void from_json(const json& j, MovieSpec& m) {
            j.at("width").get_to(m.width);
            j.at("height").get_to(m.height);
            j.at("fps").get_to(m.fps);
            if (j.contains("fileSizeLimit") && j.at("fileSizeLimit").is_number())
                j.at("fileSizeLimit").get_to(m.fileSizeLimit);
            j.at("stories").get_to(m.stories);
        }
        static void to_json(json& j, const MovieSpec& m) {
            j = {{"width", m.width}, {"height", m.height}, {"fps", m.fps}, {"stories", m.stories}};
            if (m.fileSizeLimit > 0)
                j["fileSizeLimit"] = m.fileSizeLimit;
        }

        void Destroy() {
            for (auto& s : stories) {
                s.Destroy();
            }
            stories.clear();
        }
    };
    void from_json(const json& j, MovieSpec& m) {
        MovieSpec::from_json(j, m);
    }
    void to_json(json& j, const MovieSpec& m) {
        MovieSpec::to_json(j, m);
    }

    class Output {
    public:
        std::string url;
        static void from_json(const json& j, Output& o) {
            j.at("url").get_to(o.url);
        }
    };
    void from_json(const json& j, Output& o) {
        Output::from_json(j, o);
    }

    class Movie {
    public:
        std::string type = "movie";
        MovieSpec video;
        static void from_json(const json& j, Movie& m) {
            j.at("type").get_to(m.type);
            j.at("video").get_to(m.video);
        }
        static void to_json(json& j, const Movie& m) {
            j = {{"type", m.type}, {"video", m.video}};
        }

        void Destroy() {
            video.Destroy();
        }
    };
    void from_json(const json& j, Movie& m) {
        Movie::from_json(j, m);
    }
    void to_json(json& j, const Movie& m) {
        Movie::to_json(j, m);
    }

}
