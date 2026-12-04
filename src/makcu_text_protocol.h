#pragma once
#include <charconv>
#include <optional>
#include <string_view>
#include <system_error>

namespace MakcuTextProtocol {
inline bool hasPrompt(std::string_view response) noexcept {
    return response.find(">>>") != std::string_view::npos;
}

// MAKCU text queries may echo the command before the scalar result.
// Parse only a complete prompt-terminated response and accept the last
// standalone integer line, never a partial echo or a binary frame.
inline std::optional<int> parseScalarReply(std::string_view response) noexcept {
    const auto prompt=response.rfind(">>>");
    if(prompt==std::string_view::npos)return std::nullopt;
    response=response.substr(0,prompt);
    std::optional<int> value;
    while(!response.empty()){
        const auto end=response.find('\n');
        auto line=response.substr(0,end);
        response=end==std::string_view::npos?std::string_view{}:response.substr(end+1);
        while(!line.empty()&&(line.front()==' '||line.front()=='\t'||line.front()=='\r'))line.remove_prefix(1);
        while(!line.empty()&&(line.back()==' '||line.back()=='\t'||line.back()=='\r'))line.remove_suffix(1);
        if(line.empty()||line.starts_with("km."))continue;
        if(line=="ERR"||line=="ERROR")return std::nullopt;
        int parsed=0;
        const auto result=std::from_chars(line.data(),line.data()+line.size(),parsed);
        if(result.ec==std::errc{}&&result.ptr==line.data()+line.size())value=parsed;
    }
    return value;
}
}
