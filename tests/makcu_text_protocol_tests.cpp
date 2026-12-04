#include "../src/makcu_text_protocol.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>

int main(){
    using MakcuTextProtocol::hasPrompt;
    const auto enableMask=MakcuTextProtocol::physicalMaskCommands(true);
    assert(enableMask[0]=="km.move_mask(1,1,1,1)");
    assert(enableMask[1]=="km.lock_mx(1)");
    assert(enableMask[2]=="km.lock_my(1)");
    const auto releaseMask=MakcuTextProtocol::physicalMaskCommands(false);
    assert(releaseMask[0]=="km.lock_mx(0)");
    assert(releaseMask[1]=="km.lock_my(0)");
    assert(releaseMask[2]=="km.move_mask(0,0,0,0)");
    using MakcuTextProtocol::parseScalarReply;
    assert(hasPrompt("0\r\n>>> "));
    assert(!hasPrompt("km.ec"));
    assert(parseScalarReply("km.echo()\r\n1\r\n>>> ")==1);
    assert(parseScalarReply("km.echo(0)\r\n>>> ")==0);
    assert(parseScalarReply("km.echo(1)\r\n>>> ")==1);
    assert(parseScalarReply("km.lock_mx(1)\r\n>>> ")==1);
    assert(parseScalarReply("km.lock_my(0)\r\n>>> ")==0);
    assert(parseScalarReply("km.api_version(2)\r\n>>> ")==2);
    assert(parseScalarReply("km.echo()\r\nkm.echo(0)\r\n>>> ")==0);
    assert(parseScalarReply("1\r\n>>> ")==1);
    assert(parseScalarReply("km.lock_mx()\r\n0\r\n>>> ")==0);
    assert(parseScalarReply(">>> >>> 0\r\n\r\n>>> ")==0);
    assert(parseScalarReply(">>> 0\r\n>>> ")==0);
    assert(parseScalarReply("km.lock_mx()\r\n>>> 0\r\n>>> ")==0);
    assert(parseScalarReply(">>> >>> 1\r\n>>> ")==1);
    assert(parseScalarReply("250\r\n>>> ")==250);
    assert(!parseScalarReply("km.ec"));
    assert(!parseScalarReply("ERR\r\n>>> "));
    assert(!parseScalarReply("km.lock_mx()\r\n>>> "));
    assert(parseScalarReply("km.echo()\r\n1\r\nkm.lock_mx()\r\n0\r\n>>> ")==0);
    std::cout<<"MAKCU text protocol parser tests passed\n";
}
