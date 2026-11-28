package main

import (
	"encoding/binary"
	"log"
	"path/filepath"
	"regexp"
	"strings"
	"time"
	"unsafe"

	"github.com/amnezia-vpn/amneziawg-go/v3/tun"
	"golang.org/x/sys/windows"
)

var tcpTable = windows.NewLazySystemDLL("iphlpapi.dll").NewProc("GetExtendedTcpTable")
var codexFolder = regexp.MustCompile(`(?i)^[a-z]:\\(?:[^\\]+\\)*WindowsApps\\OpenAI\.Codex_[0-9]+(?:\.[0-9]+){3}_(?:x64|x86|arm64)__2p2nqsd0c76g0\\app\\(ChatGPT\.exe|resources\\codex\.exe)$`)

type tcp4Tuple struct {
	local, remote         [4]byte
	localPort, remotePort uint16
}

type tunnelFlowProbe struct {
	tun.Device
	last   time.Time
	counts [5]uint64
}

func (p *tunnelFlowProbe) Read(bufs [][]byte, sizes []int, offset int) (int, error) {
	n, err := p.Device.Read(bufs, sizes, offset)
	var candidates []tcp4Tuple
	for i := 0; i < n; i++ {
		if key, ok := initialFlow(bufs[i][offset : offset+sizes[i]]); ok {
			candidates = append(candidates, key)
		}
	}
	if len(candidates) == 0 {
		return n, err
	}
	table := readTCPTable()
	for _, candidate := range candidates {
		pid := findOwner(table, candidate)
		p.counts[processCategory(pid)]++
	}
	now := time.Now()
	if now.Sub(p.last) >= time.Second {
		p.last = now
		log.Printf("AWG flow probe: chatgpt=%d codex=%d vpnControl=%d other=%d missing=%d",
			p.counts[0], p.counts[1], p.counts[2], p.counts[3], p.counts[4])
	}
	return n, err
}

func initialFlow(packet []byte) (tcp4Tuple, bool) {
	if len(packet) < 40 || packet[0]>>4 != 4 || packet[9] != 6 ||
		binary.BigEndian.Uint16(packet[6:8])&0x3fff != 0 {
		return tcp4Tuple{}, false
	}
	offset := int(packet[0]&15) * 4
	if offset < 20 || len(packet) < offset+20 {
		return tcp4Tuple{}, false
	}
	tcp := packet[offset:]
	if tcp[13]&0x12 != 0x02 || binary.BigEndian.Uint16(tcp[2:4]) != 443 {
		return tcp4Tuple{}, false
	}
	return tcp4Tuple{[4]byte(packet[12:16]), [4]byte(packet[16:20]),
		binary.BigEndian.Uint16(tcp[0:2]), binary.BigEndian.Uint16(tcp[2:4])}, true
}

func readTCPTable() []byte {
	const tcpOwnerPIDConnections = 4
	if tcpTable.Find() != nil {
		return nil
	}
	var size uint32
	var data []byte
	for attempt := 0; attempt < 4; attempt++ {
		var buffer uintptr
		if len(data) != 0 {
			buffer = uintptr(unsafe.Pointer(&data[0]))
		}
		result, _, _ := tcpTable.Call(buffer, uintptr(unsafe.Pointer(&size)), 0, windows.AF_INET, tcpOwnerPIDConnections, 0)
		if result == 0 && len(data) >= 4 {
			return data
		}
		if result != uintptr(windows.ERROR_INSUFFICIENT_BUFFER) || size < 4 || size > 16*1024*1024 {
			return nil
		}
		data = make([]byte, size)
	}
	return nil
}

func findOwner(table []byte, key tcp4Tuple) uint32 {
	if len(table) < 4 {
		return 0
	}
	count := int(binary.LittleEndian.Uint32(table))
	if count > (len(table)-4)/24 {
		return 0
	}
	for i := 0; i < count; i++ {
		row := table[4+i*24 : 4+(i+1)*24]
		state := binary.LittleEndian.Uint32(row)
		if state != 3 && state != 5 {
			continue
		}
		if [4]byte(row[4:8]) == key.local && [4]byte(row[12:16]) == key.remote &&
			binary.BigEndian.Uint16(row[8:10]) == key.localPort && binary.BigEndian.Uint16(row[16:18]) == key.remotePort {
			return binary.LittleEndian.Uint32(row[20:24])
		}
	}
	return 0
}

func processCategory(pid uint32) int {
	if pid == 0 {
		return 4
	}
	process, err := windows.OpenProcess(windows.PROCESS_QUERY_LIMITED_INFORMATION, false, pid)
	if err != nil {
		return 4
	}
	defer windows.CloseHandle(process)
	var buffer [32768]uint16
	length := uint32(len(buffer))
	if windows.QueryFullProcessImageName(process, 0, &buffer[0], &length) != nil {
		return 4
	}
	path := windows.UTF16ToString(buffer[:length])
	name := strings.ToLower(filepath.Base(path))
	if name == "vpn-probe.exe" {
		return 2
	}
	if codexFolder.MatchString(path) {
		if name == "chatgpt.exe" {
			return 0
		}
		return 1
	}
	return 3
}
