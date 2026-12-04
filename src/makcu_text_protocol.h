#pragma once
#include <charconv>
#include <optional>
#include <string_view>
#include <system_error>

namespace MakcuTextProtocol {
inline bool hasPrompt(std::string_view response) noexcept {
    return response.find(">>>") != std::string_view::npos;
}

// V4 responses end in a prompt. Depending on firmware/echo state, the RX
// buffer may contain one or more prompts before the scalar. Remove prompt
// tokens from each line rather than truncating at the last prompt.
inline std::optional<int> parseScalarReply(std::string_view response) noexcept {
    std::optional<int> value;
    while(!response.empty()) {
        const auto end=response.find('\n');
        auto line=response.substr(0,end);
        response=end==std::string_view::npos?std::string_view{}:response.substr(end+1);

        while(!line.empty()&&(line.front()==' '||line.front()=='\t'||line.front()=='\r'))
            line.remove_prefix(1);
        while(!line.empty()&&(line.back()==' '||line.back()=='\t'||line.back()=='\r'))
            line.remove_suffix(1);

        // A prompt can precede the value on the same line (e.g. ">>> >>> 0")
        // or follow it ("0 >>>"). Strip every prompt token from the line.
        while(line.starts_with(">>>")) {
            line.remove_prefix(3);
            while(!line.empty()&&(line.front()==' '||line.front()=='\t'||line.front()=='\r'))
                line.remove_prefix(1);
        }
        const auto trailingPrompt=line.find(">>>");
        if(trailingPrompt!=std::string_view::npos)
            line=line.substr(0,trailingPrompt);
        while(!line.empty()&&(line.back()==' '||line.back()=='\t'||line.back()=='\r'))
            line.remove_suffix(1);
        if(line.empty())continue;
        if(line=="ERR"||line=="ERROR")return std::nullopt;

        // Queries may return a bare decimal line or a named scalar such as
        // "km.echo(0)" / "km.lock_mx(1)". Empty parentheses are query echoes.
        std::string_view scalar=line;
        if(line.starts_with("km.")) {
            const auto open=line.find('(');
            const auto close=line.rfind(')');
            if(open==std::string_view::npos||close!=line.size()-1||close<=open+1)
                continue;
            scalar=line.substr(open+1,close-open-1);
        }
        int parsed=0;
        const auto result=std::from_chars(scalar.data(),scalar.data()+scalar.size(),parsed);
        if(result.ec==std::errc{}&&result.ptr==scalar.data()+scalar.size())
            value=parsed;
    }
    return value;
}
}
