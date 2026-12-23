#pragma once
#include <stdexcept>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <mstcpip.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#endif
namespace quesail {
template<class Socket> void abortSocket(Socket socket){
#ifdef Q_OS_WIN
    shutdown(socket,SD_BOTH);
#else
    shutdown(socket,SHUT_RDWR);
#endif
}

template<class Socket> void configureKeepAlive(Socket socket,int seconds){
    if(seconds<=0)return;
    int enabled=1;
#ifdef Q_OS_WIN
    if(setsockopt(socket,SOL_SOCKET,SO_KEEPALIVE,reinterpret_cast<const char*>(&enabled),sizeof(enabled)))return;
    tcp_keepalive options{};options.onoff=1;options.keepalivetime=static_cast<u_long>(seconds)*1000UL;options.keepaliveinterval=10000;DWORD returned=0;
    (void)WSAIoctl(socket,SIO_KEEPALIVE_VALS,&options,sizeof(options),nullptr,0,&returned,nullptr,nullptr);
#else
    if(setsockopt(socket,SOL_SOCKET,SO_KEEPALIVE,&enabled,sizeof(enabled)))return;
#ifdef Q_OS_MACOS
    (void)setsockopt(socket,IPPROTO_TCP,TCP_KEEPALIVE,&seconds,sizeof(seconds));
#elif defined(TCP_KEEPIDLE)
    (void)setsockopt(socket,IPPROTO_TCP,TCP_KEEPIDLE,&seconds,sizeof(seconds));
#endif
#endif
}
}
