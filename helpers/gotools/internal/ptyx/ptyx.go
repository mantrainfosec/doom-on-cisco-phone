// Package ptyx implements a minimal pty allocator (no cgo, no deps).
package ptyx

import (
	"fmt"
	"os"
	"syscall"
	"unsafe"
)

const (
	tiocgptn   = 0x80045430 // TIOCGPTN: get pts number (_IOR('T',0x30))
	tiocsptlck = 0x40045431 // TIOCSPTLCK: unlock ptmx (_IOW('T',0x31))
	tiocswinsz = 0x5414     // TIOCSWINSZ
)

type winsize struct {
	row, col, xpix, ypix uint16
}

// Open allocates a pty pair. Returns the master file and the slave path.
func Open(cols, rows int) (*os.File, string, error) {
	ptmx, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		return nil, "", err
	}
	var unlock int32
	if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, ptmx.Fd(), uintptr(tiocsptlck), uintptr(unsafe.Pointer(&unlock))); errno != 0 {
		ptmx.Close()
		return nil, "", fmt.Errorf("unlockpt: %w", errno)
	}
	var n uint32
	if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, ptmx.Fd(), uintptr(tiocgptn), uintptr(unsafe.Pointer(&n))); errno != 0 {
		ptmx.Close()
		return nil, "", fmt.Errorf("ptsname: %w", errno)
	}
	slavePath := fmt.Sprintf("/dev/pts/%d", n)
	ws := winsize{row: uint16(rows), col: uint16(cols)}
	syscall.Syscall(syscall.SYS_IOCTL, ptmx.Fd(), uintptr(tiocswinsz), uintptr(unsafe.Pointer(&ws)))
	return ptmx, slavePath, nil
}

// SlavePath opens the slave side (for wiring into a child as controlling tty
// the caller uses exec.Cmd with Setsid+Setctty and the slave file as stdio).
func SlavePath(path string) (*os.File, error) {
	return os.OpenFile(path, os.O_RDWR, 0)
}
