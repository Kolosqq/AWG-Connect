package main

import (
	"encoding/binary"
	"testing"
)

func TestFindOwnerForFirstPacket(t *testing.T) {
	packet := make([]byte, 40)
	packet[0], packet[9], packet[33] = 0x45, 6, 2
	copy(packet[12:], []byte{192, 0, 2, 100})
	copy(packet[16:], []byte{198, 51, 100, 5})
	binary.BigEndian.PutUint16(packet[20:], 49152)
	binary.BigEndian.PutUint16(packet[22:], 443)
	key, ok := initialFlow(packet)
	if !ok {
		t.Fatal("SYN not classified")
	}
	table := make([]byte, 52)
	binary.LittleEndian.PutUint32(table, 2)
	for i, pid := range []uint32{104, 109} {
		row := table[4+i*24:]
		binary.LittleEndian.PutUint32(row, 3)
		copy(row[4:8], packet[12:16])
		copy(row[12:16], packet[16:20])
		binary.BigEndian.PutUint16(row[8:10], uint16(49151+i))
		binary.BigEndian.PutUint16(row[16:18], 443)
		binary.LittleEndian.PutUint32(row[20:24], pid)
	}
	if pid := findOwner(table, key); pid != 109 {
		t.Fatalf("selected PID=%d; expected 109", pid)
	}
	if pid := findOwner(table[:28], key); pid != 0 {
		t.Fatal("truncated table returned a PID")
	}
	packet[33] = 0x12
	if _, ok := initialFlow(packet); ok {
		t.Fatal("accepted a SYN-ACK as new flow")
	}
}

func TestPackageProcessPath(t *testing.T) {
	const app = `C:\Program Files\WindowsApps\OpenAI.Codex_26.1120.6357.0_x64__2p2nqsd0c76g0\app\`
	for _, image := range []string{app + "ChatGPT.exe", app + `resources\codex.exe`} {
		if !codexFolder.MatchString(image) {
			t.Fatal("actual package path did not match")
		}
	}
	for _, image := range []string{app + "codex.exe", `C:\Temp\codex.exe`, app + `resources\node.exe`} {
		if codexFolder.MatchString(image) {
			t.Fatal("unrelated path matched")
		}
	}
}
