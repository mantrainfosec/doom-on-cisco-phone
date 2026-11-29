// phshot: standalone screenshot — replicates mphone GdCaptureScreen:
// read() /dev/fb0 row by row (792 B/row, 16bpp RGB565, 396x162), build a
// 24-bit BMP (bottom-up, same as mphone), POST multipart to the host or save
// to a file. Works with mphone frozen (no mphone dependency).
package main

import (
	"bytes"
	"encoding/binary"
	"flag"
	"fmt"
	"io"
	"mime/multipart"
	"net/http"
	"os"
	"strings"
	"time"
)

const (
	w, h     = 396, 162
	rowBytes = w * 2
)

func main() {
	out := flag.String("file", "", "write BMP to this file instead of POST")
	host := flag.String("host", "", "upload host host:port (POST /upload)")
	flag.Parse()
	if *out == "" && *host == "" {
		fmt.Fprintln(os.Stderr, "need -host <host:port> (or -file to save locally)")
		os.Exit(1)
	}

	fb, err := os.Open("/dev/fb0")
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer fb.Close()

	// read rows bottom-up like GdCaptureScreen (fseek to (h-1-y)*rowBytes)
	pix := make([]byte, w*h*3)
	row := make([]byte, rowBytes)
	for y := 0; y < h; y++ {
		if _, err := fb.ReadAt(row, int64(h-1-y)*rowBytes); err != nil && err != io.EOF {
			fmt.Fprintln(os.Stderr, "read row", y, err)
			os.Exit(1)
		}
		for x := 0; x < w; x++ {
			v := binary.LittleEndian.Uint16(row[x*2:])
			r5, g6, b5 := v>>11, (v>>5)&0x3f, v&0x1f
			i := (y*w + x) * 3
			pix[i] = byte(b5 * 255 / 31)   // BMP is BGR
			pix[i+1] = byte(g6 * 255 / 63) //
			pix[i+2] = byte(r5 * 255 / 31) //
		}
	}

	bmp := buildBMP(pix)
	if *out != "" {
		if err := os.WriteFile(*out, bmp, 0644); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		fmt.Printf("wrote %s (%d bytes)\n", *out, len(bmp))
		return
	}

	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	part, _ := mw.CreateFormFile("uploadfile", "screen.bmp")
	part.Write(bmp)
	mw.Close()
	cli := &http.Client{Timeout: 15 * time.Second}
	resp, err := cli.Post("http://"+*host+"/upload", "multipart/form-data; boundary="+mw.Boundary(), &body)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	b, _ := io.ReadAll(io.LimitReader(resp.Body, 200))
	fmt.Printf("upload: HTTP %d %s\n", resp.StatusCode, strings.TrimSpace(string(b)))
}

func buildBMP(pix []byte) []byte {
	fileSize := 14 + 40 + len(pix)
	b := make([]byte, 0, fileSize)
	u32 := func(v uint32) []byte { var x [4]byte; binary.LittleEndian.PutUint32(x[:], v); return x[:] }
	u16 := func(v uint16) []byte { var x [2]byte; binary.LittleEndian.PutUint16(x[:], v); return x[:] }
	b = append(b, 'B', 'M')
	b = append(b, u32(uint32(fileSize))...)
	b = append(b, u32(0)...)
	b = append(b, u32(14+40)...)
	b = append(b, u32(40)...)
	b = append(b, u32(w)...)
	b = append(b, u32(h)...)
	b = append(b, u16(1)...)
	b = append(b, u16(24)...)
	b = append(b, u32(0)...)
	b = append(b, u32(uint32(len(pix)))...)
	b = append(b, u32(2835)...)
	b = append(b, u32(2835)...)
	b = append(b, u32(0)...)
	b = append(b, u32(0)...)
	b = append(b, pix...)
	return b
}
