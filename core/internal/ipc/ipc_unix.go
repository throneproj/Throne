//go:build linux || darwin

package ipc

import (
	"fmt"
	"net"
)

// Dial connects to a socket Throne listens on; ErrPeer when another process answers.
func Dial(socketName string, expectedPid int) (net.Conn, error) {
	conn, err := net.Dial("unix", socketName)
	if err != nil {
		return nil, err
	}

	uc, ok := conn.(*net.UnixConn)
	if !ok {
		conn.Close()
		return nil, fmt.Errorf("%w: dial returned %T, expected *net.UnixConn", ErrPeer, conn)
	}
	rc, err := uc.SyscallConn()
	if err != nil {
		conn.Close()
		return nil, fmt.Errorf("%w: SyscallConn: %v", ErrPeer, err)
	}

	var peerPid int
	var sockErr error
	if cerr := rc.Control(func(fd uintptr) {
		peerPid, sockErr = getServerPid(int(fd))
	}); cerr != nil {
		conn.Close()
		return nil, fmt.Errorf("%w: Control: %v", ErrPeer, cerr)
	}
	if sockErr != nil {
		conn.Close()
		return nil, fmt.Errorf("%w: get peer pid: %v", ErrPeer, sockErr)
	}
	if peerPid != expectedPid {
		conn.Close()
		return nil, fmt.Errorf("%w: socket peer pid %d does not match expected parent pid %d", ErrPeer, peerPid, expectedPid)
	}
	return conn, nil
}
