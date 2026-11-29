// phwrite: paint a test pattern the way mphone does: write() 16bpp rows to
// /dev/fb0 (screen buffer = 396*2 bytes/row x 162), then ioctl 0x400450D7
// (NT7553E_DMA_update) to flag the frame for the coprocessor.
// usage: phwrite [-read]   (-read: dump current fb0 read() content first)
package main

import (
	"encoding/binary"
	"flag"
	"fmt"
	"os"
	"syscall"
	"time"
	"unsafe"
)

const (
	w, h     = 396, 162
	rowBytes = w * 2
	fbLen    = rowBytes * h
	dmaUpd   = 0x400450d7
)

func main() {
	doRead := flag.Bool("read", false, "dump current fb via read()")
	mode := flag.String("mode", "stripes", "stripes|bands|gray")
	useMmap := flag.Bool("mmap", false, "write via mmap instead of write()")
	inFile := flag.String("in", "", "read raw 16bpp buffer from file instead of generating")
	repeat := flag.Int("repeat", 1, "call DMA_update N times (beats one-shot pending flag)")
	dumpPhys := flag.String("dumpphys", "", "dump /dev/mem phys (hex,len) e.g. 461a0000,79200 to /tmp/phys.raw")
	width := flag.Int("w", 396, "logical row width for halves mode")
	hammer := flag.Int("hammer", 0, "call DMA_update N times with 20ms sleep between")
	nopush := flag.Bool("nopush", false, "skip DMA_update ioctls entirely")
	showPhys := flag.Bool("phys", false, "print physical address of mmap")
	pushOnly := flag.Bool("pushonly", false, "just fire one DMA_update ioctl, write nothing")
	bl := flag.Int("bl", -1, "LCD backlight: 1=on 0=off (ioctl 0x4004460B)")
	flag.Parse()
	fb, err := os.OpenFile("/dev/fb0", os.O_RDWR, 0)
	if *dumpPhys != "" {
		var base, ln uint64
		fmt.Sscanf(*dumpPhys, "%x,%d", &base, &ln)
		mem, err := os.OpenFile("/dev/mem", os.O_RDWR, 0)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		pg := base &^ 0xfff
		mm, err := syscall.Mmap(int(mem.Fd()), int64(pg), int(ln)+(1<<12), syscall.PROT_READ, syscall.MAP_SHARED)
		if err != nil {
			fmt.Fprintln(os.Stderr, "mmap:", err)
			os.Exit(1)
		}
		os.WriteFile("/tmp/phys.raw", mm[base-pg:base-pg+ln], 0644)
		fmt.Printf("dumped %d bytes from %x\n", ln, base)
		return
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer fb.Close()

	if *bl >= 0 {
		r, _, e := syscall.Syscall(syscall.SYS_IOCTL, fb.Fd(), 0x4004460B,
			uintptr(*bl))
		fmt.Printf("backlight=%d: ioctl r=%d err=%v\n", *bl, r, e)
		return
	}

	if *pushOnly {
		r, _, e := syscall.Syscall(syscall.SYS_IOCTL, fb.Fd(), dmaUpd, 0)
		fmt.Printf("pushonly: ioctl r=%d err=%v\n", r, e)
		return
	}

	if *doRead {
		buf := make([]byte, fbLen)
		n, err := fb.ReadAt(buf, 0)
		fmt.Printf("read %d bytes err=%v\n", n, err)
		// save raw for host-side inspection
		os.WriteFile("/tmp/fb_read.raw", buf[:n], 0644)
		return
	}

	var buf []byte
	if *inFile != "" {
		buf, err = os.ReadFile(*inFile)
		if err != nil || len(buf) < 85536 {
			fmt.Fprintf(os.Stderr, "in: %v len=%d\n", err, len(buf))
			os.Exit(1)
		}
	} else {
		buf = make([]byte, fbLen)
	}
	if *mode == "rot50" {
		// rotate each 396-byte row right by 50 bytes (mphone's own pixels)
		src, err := os.ReadFile("/tmp/fb_native.raw")
		if err != nil || len(src) < 85536 {
			fmt.Fprintf(os.Stderr, "rot50: %v\n", err)
			os.Exit(1)
		}
		for r := 0; r < 216; r++ {
			for x := 0; x < w; x++ {
				buf[r*w+x] = src[r*w+(x+396-50)%w]
			}
		}
	} else if *mode == "halves" {
		// left half black, right half white (0x00=white, 0xff=black)
		w := *width
		for r := 0; r < fbLen/w; r++ {
			for x := 0; x < w; x++ {
				if x < w/2 {
					buf[r*w+x] = 0xff
				} else {
					buf[r*w+x] = 0x00
				}
			}
		}
	} else if *mode == "ramp32" {
		// 32 vertical stripes, 8px wide, low byte 0x00..0xF8 step 8.
		// x=0 is the RIGHT edge, so stripe 0 appears rightmost.
		for y := 0; y <= 160; y++ {
			for x := 0; x <= 263; x++ {
				o := y*528 + x*2
				var v uint16
				if x < 256 {
					v = uint16((x / 8) * 8)
				} else {
					v = 0x00ff
				}
				buf[o] = byte(v)
				buf[o+1] = 0
			}
		}
	} else if *mode == "uquad6" {
		// two boxes, 4-byte "colours" = alternating pixel pairs:
		// left box ff00,df00,df00... right box 5200,8a00,8a00...
		px := func(x, y int, v uint16) {
			o := y*528 + x*2
			buf[o] = byte(v)
			buf[o+1] = byte(v >> 8)
		}
		for y := 0; y <= 160; y++ {
			for x := 0; x <= 263; x++ {
				var v uint16
				if x < 132 {
					if x%2 == 0 {
						v = 0x00ff
					} else {
						v = 0x00df
					}
				} else {
					if x%2 == 0 {
						v = 0x0052
					} else {
						v = 0x008a
					}
				}
				px(x, y, v)
			}
		}
	} else if *mode == "uquad5" {
		// quadrants with user-specified raw bytes: ff00, df00, 5200, 8a00
		px := func(x, y int, v uint16) {
			o := y*528 + x*2
			buf[o] = byte(v)
			buf[o+1] = byte(v >> 8)
		}
		for y := 0; y <= 160; y++ {
			for x := 0; x <= 263; x++ {
				var v uint16
				switch {
				case x == 0 || x == 263 || y == 0 || y == 160:
					v = 0xffff // black frame
				case y < 80 && x < 132:
					v = 0x00ff // "ff00"
				case y < 80:
					v = 0x00df // "df00"
				case x < 132:
					v = 0x0052 // "5200"
				default:
					v = 0x008a // "8a00"
				}
				px(x, y, v)
			}
		}
	} else if *mode == "comb" {
		// 0x80 in even bytes, 0x00 in odd bytes:
		// 16bpp model -> uniform grey; 8bpp model -> dense stripes
		for i := range buf {
			if i%2 == 0 {
				buf[i] = 0x80
			} else {
				buf[i] = 0x00
			}
		}
	} else if *mode == "uquad4" {
		// grey level in LOW byte, high byte = 0x00
		px := func(x, y int, v uint16) {
			o := y*528 + x*2
			buf[o] = byte(v)
			buf[o+1] = byte(v >> 8)
		}
		for y := 0; y <= 160; y++ {
			for x := 0; x <= 263; x++ {
				var v uint16
				switch {
				case x == 0 || x == 263 || y == 0 || y == 160:
					v = 0xffff // black frame
				case y < 80 && x < 132:
					v = 0x0018 // lightest
				case y < 80:
					v = 0x005a
				case x < 132:
					v = 0x009c
				default:
					v = 0x00de // darkest
				}
				px(x, y, v)
			}
		}
	} else if *mode == "uquad3" {
		// like uquad2 but grey level in HIGH byte, low byte = 0x00
		px := func(x, y int, v uint16) {
			o := y*528 + x*2
			buf[o] = byte(v)
			buf[o+1] = byte(v >> 8)
		}
		for y := 0; y <= 160; y++ {
			for x := 0; x <= 263; x++ {
				var v uint16
				switch {
				case x == 0 || x == 263 || y == 0 || y == 160:
					v = 0xffff // black frame
				case y < 80 && x < 132:
					v = 0x1800 // lightest
				case y < 80:
					v = 0x5a00
				case x < 132:
					v = 0x9c00
				default:
					v = 0xde00 // darkest
				}
				px(x, y, v)
			}
		}
	} else if *mode == "uquad2" {
		// uframe + 4 quadrants in 4 distinct grey shades (RGB565 grey ramp)
		px := func(x, y int, v uint16) {
			o := y*528 + x*2
			buf[o] = byte(v)
			buf[o+1] = byte(v >> 8)
		}
		grey := func(g5 int) uint16 { // g5: 0=white .. 31=black (inverted)
			g6 := 2 * g5
			if g6 > 63 {
				g6 = 63
			}
			return uint16(g5)<<11 | uint16(g6)<<5 | uint16(g5)
		}
		for y := 0; y <= 160; y++ {
			for x := 0; x <= 263; x++ {
				var v uint16
				switch {
				case x == 0 || x == 263 || y == 0 || y == 160:
					v = 0xffff // black frame
				case y < 80 && x < 132:
					v = grey(3) // bottom-right: lightest
				case y < 80:
					v = grey(11) // bottom-left: light-mid
				case x < 132:
					v = grey(19) // top-right: dark-mid
				default:
					v = grey(27) // top-left: darkest
				}
				px(x, y, v)
			}
		}
	} else if *mode == "uquad" {
		// uframe + interior split into 4 rectangles (2x2 quadrants):
		// bottom-right white, bottom-left black, top-right grey, top-left dark grey
		// user model: 264x160, 2B/px, (0,0)=bottom-right, stride 528, row0=bottom
		px := func(x, y int, v uint16) {
			o := y*528 + x*2
			buf[o] = byte(v)
			buf[o+1] = byte(v >> 8)
		}
		const (
			white = 0x0000
			black = 0xffff
			grey1 = 0xaaaa // darker grey (inverted polarity)
			grey2 = 0x5555 // lighter grey
		)
		for y := 0; y <= 160; y++ {
			for x := 0; x <= 263; x++ {
				var v uint16
				switch {
				case x == 0 || x == 263 || y == 0 || y == 160:
					v = black // frame
				case y < 80 && x < 132:
					v = white // bottom-right
				case y < 80:
					v = black // bottom-left
				case x < 132:
					v = grey1 // top-right
				default:
					v = grey2 // top-left
				}
				px(x, y, v)
			}
		}
	} else if *mode == "uframe" {
		// user model: 264x160 visible, 2 bytes/px, (0,0)=bottom-right,
		// (263,160)=top-left. 1px black frame on those corners, rest white.
		// black = 0xffff, white = 0x0000. row stride = 528 bytes, row 0 = bottom.
		for i := range buf {
			buf[i] = 0x00
		}
		for y := 0; y <= 160; y++ {
			row := y * 528
			// x=0 (right edge) and x=263 (left edge)
			buf[row] = 0xff
			buf[row+1] = 0xff
			buf[row+526] = 0xff
			buf[row+527] = 0xff
		}
		// y=0 (bottom) and y=160 (top) full rows
		for i := 0; i < 528; i++ {
			buf[i] = 0xff
			buf[160*528+i] = 0xff
		}
	} else if *mode == "frame10" {
		// border: left x=4, right x=519, top r=160, bottom r=0
		w := *width
		for r := 0; r < 161; r++ {
			for x := 0; x < w; x++ {
				var v byte = 0x00
				if r == 0 || r == 160 || x == 0 || x == 526 {
					v = 0xff
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "frame9" {
		// border: left x=4, right x=517, top r=160, bottom r=0
		w := *width
		for r := 0; r < 161; r++ {
			for x := 0; x < w; x++ {
				var v byte = 0x00
				if r == 0 || r == 160 || x == 4 || x == 517 {
					v = 0xff
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "frame8" {
		// border: left x=3, right x=521, top r=160, bottom r=0
		w := *width
		for r := 0; r < 161; r++ {
			for x := 0; x < w; x++ {
				var v byte = 0x00
				if r == 0 || r == 160 || x == 3 || x == 521 {
					v = 0xff
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "frame7" {
		// border: left x=2, right x=519, top r=160, bottom r=0
		w := *width
		for r := 0; r < 161; r++ {
			for x := 0; x < w; x++ {
				var v byte = 0x00
				if r == 0 || r == 160 || x == 2 || x == 519 {
					v = 0xff
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "frame6" {
		// border: left x=3, right x=518, top r=160, bottom r=0
		w := *width
		for r := 0; r < 161; r++ {
			for x := 0; x < w; x++ {
				var v byte = 0x00
				if r == 0 || r == 160 || x == 3 || x == 518 {
					v = 0xff
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "frame5" {
		// border: sides inset 3px (x=3..524), top/bottom at r=160/0
		w := *width
		for r := 0; r < 161; r++ {
			for x := 0; x < w; x++ {
				var v byte = 0x00
				if r == 0 || r == 160 || x == 3 || x == 524 {
					v = 0xff
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "head20" {
		// first 20 bytes black, rest white
		for i := range buf {
			buf[i] = 0x00
		}
		for i := 0; i < 20; i++ {
			buf[i] = 0xff
		}
	} else if *mode == "diag" {
		// one black pixel at byte k*528 (x=0 of each buffer row)
		w := *width
		for i := range buf {
			buf[i] = 0x00
		}
		for k := 0; k < fbLen/w; k++ {
			for d := 0; d < 4; d++ {
				buf[k*w+d] = 0xff
			}
		}
	} else if *mode == "frame4" {
		// 10px black bands on all four edges of the 528x162 buffer
		w := *width
		for r := 0; r < 162; r++ {
			for x := 0; x < w; x++ {
				var v byte = 0x00
				if r < 10 || r > 151 || x < 10 || x > w-11 {
					v = 0xff
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "frame3" {
		// border exactly on the visible window: x=1..527, r=0..160
		w := *width
		for r := 0; r < 161; r++ {
			for x := 1; x < w; x++ {
				var v byte = 0x00
				if r == 0 || r == 160 || x == 1 || x == w-1 {
					v = 0xff
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "hruler" {
		// black horizontal lines at buffer rows 0,27,54,81,107
		w := *width
		marks := [5]int{0, 27, 54, 81, 107}
		for r := 0; r < 108; r++ {
			v := byte(0x00)
			for _, m := range marks {
				if r == m {
					v = 0xff
				}
			}
			for x := 0; x < w; x++ {
				buf[r*w+x] = v
			}
		}
	} else if *mode == "frame2" {
		// border: left at x=2, right at x=w-1, bottom at r=0, top at r=105
		w := *width
		for r := 0; r < 108; r++ {
			for x := 0; x < w; x++ {
				var v byte = 0x00
				if r == 0 || r == 105 || x == 2 || x == w-1 {
					v = 0xff
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "frame" {
		// 1px black border, white inside
		w := *width
		h := fbLen / w
		for r := 0; r < h; r++ {
			for x := 0; x < w; x++ {
				var v byte = 0x00 // white
				if r == 0 || r == h-1 || x == 0 || x == w-1 {
					v = 0xff // black
				}
				buf[r*w+x] = v
			}
		}
	} else if *mode == "vruler" {
		// black vertical lines at bytes 10,140,264,390,518 of each row
		w := *width
		h := fbLen / w
		marks := [5]int{10, 140, 264, 390, 518}
		for r := 0; r < h; r++ {
			for x := 0; x < w; x++ {
				buf[r*w+x] = 0x00 // white
			}
			for _, m := range marks {
				if m < w {
					buf[r*w+m] = 0xff
				}
			}
		}
	} else if *mode == "h3" {
		// buffer rows: top third black, middle mid-grey, bottom white
		w := *width
		h := fbLen / w
		for r := 0; r < h; r++ {
			var v byte
			switch {
			case r < h/3:
				v = 0xff // black
			case r < 2*h/3:
				v = 0x80 // grey
			default:
				v = 0x00 // white
			}
			for x := 0; x < w; x++ {
				buf[r*w+x] = v
			}
		}
	} else if *mode == "halvesh" {
		// top half black, bottom half white (0x00=white, 0xff=black)
		w := *width
		h := fbLen / w
		for r := 0; r < h; r++ {
			var v byte = 0x00
			if r < h/2 {
				v = 0xff
			}
			for x := 0; x < w; x++ {
				buf[r*w+x] = v
			}
		}
	} else if *mode == "g8gray" {
		for i := range buf {
			buf[i] = 0x80
		}
	} else if *mode == "g8lines" || *mode == "g8ruler" {
		for ly := 0; ly < 108; ly++ {
			for x := 0; x < w; x++ {
				g := byte(0xff)
				switch *mode {
				case "g8lines":
					if x == 50 || x == 200 || x == 350 {
						g = 0x00
					}
				case "g8ruler":
					if x%40 == 0 || ly%20 == 0 {
						g = 0x00
					}
				}
				buf[(2*ly)*w+x] = g
				buf[(2*ly+1)*w+x] = g
			}
		}
	} else if *inFile == "" {
	for y := 0; y < h; y++ {
			for x := 0; x < w; x++ {
			var v uint16
			switch *mode {
			case "lines":
				if x == 50 || x == 200 || x == 350 {
					v = 0xffff
				}
			case "ruler":
				if x%40 == 0 || y%20 == 0 {
					v = 0xffff
				}
			case "lines2":
				if x == 25 || x == 100 || x == 175 {
					v = 0xffff
				}
				if y%2 == 1 {
					v = 0x0000
				}
			case "bands":
				switch x / (w / 4) {
				case 0:
					v = 0x0000
				case 1:
					v = 0x7BEF
				case 2:
					v = 0xBD6B
				default:
					v = 0xffff
				}
			case "gray":
				v = 0x7BEF
			default:
				switch {
				case x < 8 || y < 8 || x > w-9 || y > h-9:
					v = 0x0000
				case (x+y)%40 < 20:
					v = 0x0000
				default:
					v = 0xffff
				}
			}
			binary.LittleEndian.PutUint16(buf[y*rowBytes+x*2:], v)
		}
	}
		}
	if *useMmap {
		m, err := syscall.Mmap(int(fb.Fd()), 0, 85536, syscall.PROT_READ|syscall.PROT_WRITE, syscall.MAP_SHARED)
		if err != nil {
			fmt.Fprintln(os.Stderr, "mmap:", err)
			os.Exit(1)
		}
		copy(m, buf[:85536])
		fmt.Printf("mmap-wrote %d bytes\n", len(m))
		if *showPhys {
			pm, err := os.Open("/proc/self/pagemap")
			if err == nil {
				pmo := make([]byte, 8)
				va := uintptr(unsafe.Pointer(&m[0]))
				n, _ := pm.ReadAt(pmo, int64((va>>12)*8))
				if n == 8 {
					ent := binary.LittleEndian.Uint64(pmo)
					if ent&(1<<63) != 0 {
						pfn := ent & ((1 << 55) - 1)
						fmt.Printf("mmap phys: %x\n", pfn*4096+(uint64(va)&0xfff))
					} else {
						fmt.Printf("mmap: page not present (ent=%x)\n", ent)
					}
				}
				pm.Close()
			} else {
				fmt.Println("pagemap:", err)
			}
		}
	} else {
		n, err := fb.WriteAt(buf[:85536], 0)
		fmt.Printf("write %d bytes err=%v\n", n, err)
	}
	if !*nopush {
		if *hammer > 0 {
			for i := 0; i < *hammer; i++ {
				syscall.Syscall(syscall.SYS_IOCTL, fb.Fd(), dmaUpd, 0)
				time.Sleep(20 * time.Millisecond)
			}
			fmt.Printf("hammered %d\n", *hammer)
		}
		for i := 0; i < *repeat; i++ {
			r, _, e := syscall.Syscall(syscall.SYS_IOCTL, fb.Fd(), dmaUpd, 0)
			if i == 0 || e != 0 {
				fmt.Printf("dma_update r=%d err=%v\n", r, e)
			}
		}
	}
}
