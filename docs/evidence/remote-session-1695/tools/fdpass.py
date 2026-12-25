#!/usr/bin/env python3
"""fdpass.py <host> <port> <rcvbuf>: ssh ProxyCommand for ProxyUseFdpass=yes: hands ssh a connected socket with a small receive buffer"""
import socket,sys,array
s=socket.socket(); s.setsockopt(socket.SOL_SOCKET,socket.SO_RCVBUF,int(sys.argv[3])); s.connect((sys.argv[1],int(sys.argv[2])))
o=socket.socket(fileno=1); o.sendmsg([b'\0'],[(socket.SOL_SOCKET,socket.SCM_RIGHTS,array.array('i',[s.fileno()]))])
