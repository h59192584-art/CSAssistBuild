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
        if(line.empty())continue;
        if(line=="ERR"||line=="ERROR")return std::nullopt;

        // MAKCU V4 text queries can return a scalar either as a bare decimal
        // line ("1") or as a named result ("km.echo(0)", "km.lock_mx(1)").
        // Do not discard the latter: it is the actual response shape seen on
        // devices with the legacy-compatible text API.
        std::string_view scalar=line;
        if(line.starts_with("km.")) {
            const auto open=line.find('(');
            const auto close=line.rfind(')');
            if(open==std::string_view::npos||close!=line.size()-1||close<=open+1)
                continue; // command echo / non-scalar result
            scalar=line.substr(open+1,close-open-1);
        }
        int parsed=0;
        const auto result=std::from_chars(scalar.data(),scalar.data()+scalar.size(),parsed);
        if(result.ec==std::errc{}&&result.ptr==scalar.data()+scalar.size())value=parsed;
    }
    return value;
}
}
