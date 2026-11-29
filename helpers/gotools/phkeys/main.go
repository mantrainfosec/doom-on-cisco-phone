// phkeys: capture CP-7841 button pushes from /dev/input/event*.
//
// The DSPG keypad/hookswitch nodes are NOT standard evdev: each event is a
// 4-byte record: u16 code, u16 action (1=press, 2=release). Reads must use a
// buffer >= 4 bytes or the driver returns EINVAL.
//
//	phkeys                 # watch event0 + event1
//	phkeys -dev /dev/input/event0
package main

import (
	"flag"
	"fmt"
	"io"
	"log"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"sync"
	"time"
	"unsafe"
)

const eviocgname = 0x80ff4506

var devs multiFlag

type multiFlag []string

func (m *multiFlag) String() string { return strings.Join(*m, ",") }
func (m *multiFlag) Set(v string) error {
	*m = append(*m, v)
	return nil
}

func devName(f *os.File) string {
	var buf [256]byte
	_, _, errno := syscall.Syscall(syscall.SYS_IOCTL, f.Fd(), uintptr(eviocgname), uintptr(unsafe.Pointer(&buf[0])))
	if errno != 0 {
		return "?"
	}
	return strings.TrimRight(string(buf[:]), "\x00")
}

func watch(path string) {
	f, err := os.OpenFile(path, os.O_RDONLY, 0)
	if err != nil {
		log.Printf("%s: open: %v", path, err)
		return
	}
	defer f.Close()
	name := devName(f)
	fmt.Printf("== %s (%s)\n", path, name)
	var b [4]byte
	for {
		if _, err := io.ReadFull(f, b[:]); err != nil {
			log.Printf("%s: read: %v", path, err)
			return
		}
		code := int(b[0]) | int(b[1])<<8
		act := map[int]string{1: "PRESS", 2: "release"}[int(b[2])|int(b[3])<<8]
		if act == "" {
			act = fmt.Sprintf("act=%d", int(b[2])|int(b[3])<<8)
		}
		fmt.Printf("%s %-18s code=%-3d %s\n", time.Now().Format("15:04:05.000"), filepath.Base(path), code, act)
	}
}

func main() {
	log.SetFlags(0)
	flag.Var(&devs, "dev", "device to watch (repeatable)")
	flag.Parse()
	if len(devs) == 0 {
		m, _ := filepath.Glob("/dev/input/event*")
		devs = m
	}
	var wg sync.WaitGroup
	for _, d := range devs {
		wg.Add(1)
		go func(p string) { defer wg.Done(); watch(p) }(d)
	}
	wg.Wait()
}
