#pragma once

#include <algorithm>
#include <vector>
#include <godot_cpp/classes/font.hpp>

// 居中读数先按真实字形测宽。优先在字段之间折行，超长字段才按字符断开。
struct MapCaption {
    std::vector<godot::String> lines;
    float width=0, longest=0;
    int size=0;

    MapCaption(const godot::Ref<godot::Font> &font,godot::String text,float available,int pixels)
        : width(std::max(1.f,available)),size(pixels) {
        const auto measure=[&](const godot::String &s) {
            return font->get_string_size(s,godot::HORIZONTAL_ALIGNMENT_LEFT,-1,size).x;
        };
        while (!text.is_empty()) {
            int end=text.length();
            if (measure(text)>width) {
                int lo=1,hi=end;
                while (hi-lo>1) {
                    const int mid=(lo+hi)/2;
                    if (measure(text.substr(0,mid))<=width) lo=mid;
                    else hi=mid;
                }
                const int split=text.substr(0,lo).rfind(godot::String(U" · "));
                end=split>0 ? split : lo;
            }
            lines.push_back(text.substr(0,end));
            longest=std::max(longest,measure(lines.back()));
            text=text.substr(end).trim_prefix(godot::String(U" · "));
        }
    }
};
