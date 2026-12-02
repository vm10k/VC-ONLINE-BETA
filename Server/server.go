package main

import (
	"encoding/binary"
	"fmt"
	"net"
	"strings"
	"sync"
	"time"
)

const (
	PORT              = 51213
	MAX_GUESTS        = 126 // 1 Host + 126 Guests = 127 Players per lobby
	CLIENT_TIMEOUT_MS = 15000
)

type Guest struct {
	addr     *net.UDPAddr
	lastSeen time.Time
}

type Lobby struct {
	id          string
	name        string
	pass        string
	hostAddr    *net.UDPAddr
	hostKey     string
	hostName    string
	playersText string
	playerCount int
	lastSeen    time.Time
	guests      map[string]*Guest
}

var (
	mu        sync.Mutex
	lobbies   = make(map[string]*Lobby)
	hostRoom  = make(map[string]string) // hostKey ("ip:port") -> roomID
	guestRoom = make(map[string]string) // guestKey ("ip:port") -> roomID
)

func deleteLobby(roomID string) {
	lb, ok := lobbies[roomID]
	if !ok {
		return
	}
	delete(hostRoom, lb.hostKey)
	for gk := range lb.guests {
		delete(guestRoom, gk)
	}
	delete(lobbies, roomID)
}

func main() {
	addr := &net.UDPAddr{
		Port: PORT,
		IP:   net.ParseIP("0.0.0.0"),
	}

	conn, err := net.ListenUDP("udp4", addr)
	if err != nil {
		fmt.Printf("[SERVER ERROR] %v\n", err)
		return
	}
	defer conn.Close()

	fmt.Println("=======================================================")
	fmt.Printf(" Vice City Online Multi-Lobby Relay (Port %d UDP)\n", PORT)
	fmt.Println("=======================================================")

	go func() {
		ticker := time.NewTicker(3 * time.Second)
		defer ticker.Stop()

		for range ticker.C {
			mu.Lock()
			now := time.Now()
			for rid, lb := range lobbies {
				if now.Sub(lb.lastSeen) > time.Duration(CLIENT_TIMEOUT_MS)*time.Millisecond {
					fmt.Printf("[TIMEOUT] Lobby %s (%s) closed (Host timed out)\n", rid, lb.name)
					deleteLobby(rid)
					continue
				}
				for gk, g := range lb.guests {
					if now.Sub(g.lastSeen) > time.Duration(CLIENT_TIMEOUT_MS)*time.Millisecond {
						fmt.Printf("[TIMEOUT] Guest %s left lobby %s\n", gk, rid)
						delete(lb.guests, gk)
						delete(guestRoom, gk)
					}
				}
			}
			mu.Unlock()
		}
	}()

	buf := make([]byte, 65535)
	pkt := make([]byte, 65535)

	for {
		n, clientAddr, err := conn.ReadFromUDP(buf)
		if err != nil || n <= 0 {
			continue
		}

		key := clientAddr.String()
		now := time.Now()

		mu.Lock()

		// 1. Lobby List Query ("VCQL")
		if n == 4 && string(buf[:4]) == "VCQL" {
			var sb strings.Builder
			if len(lobbies) == 0 {
				sb.WriteString("EMPTY")
			} else {
				sent := 0
				for _, lb := range lobbies {
					if sent >= 16 {
						break
					}
					locked := "0"
					if lb.pass != "" {
						locked = "1"
					}
					sb.WriteString(fmt.Sprintf("LOBBY\t%s\t%s\t%s\t%s\t%d\t%s\n",
						lb.id, lb.hostName, lb.name, locked, lb.playerCount, lb.playersText))
					sent++
				}
			}
			conn.WriteToUDP([]byte(sb.String()), clientAddr)
			mu.Unlock()
			continue
		}

		// 2. Password Check ("VCVP\troomID\tpass")
		if n >= 5 && string(buf[:5]) == "VCVP\t" {
			parts := strings.SplitN(string(buf[5:n]), "\t", 2)
			rid := parts[0]
			pass := ""
			if len(parts) > 1 {
				pass = parts[1]
			}
			lb, ok := lobbies[rid]
			if !ok {
				conn.WriteToUDP([]byte("NOTFOUND"), clientAddr)
			} else if lb.pass == "" || lb.pass == pass {
				conn.WriteToUDP([]byte("OK"), clientAddr)
			} else {
				conn.WriteToUDP([]byte("BADPASS"), clientAddr)
			}
			mu.Unlock()
			continue
		}

		// 3. Host Registration / Keepalive ("VCHR\troomID\thostName\tlobbyName\tpass\tcount\tplayers")
		if n >= 5 && string(buf[:5]) == "VCHR\t" {
			parts := strings.SplitN(string(buf[5:n]), "\t", 6)
			if len(parts) >= 6 {
				rid, hname, lname, lpass, cntStr, plist := parts[0], parts[1], parts[2], parts[3], parts[4], parts[5]
				cnt := 1
				fmt.Sscanf(cntStr, "%d", &cnt)
				lb, exists := lobbies[rid]
				if !exists {
					lb = &Lobby{
						id:     rid,
						guests: make(map[string]*Guest),
					}
					lobbies[rid] = lb
					fmt.Printf("[NEW LOBBY] %s | Name: '%s' | Host: %s (%s) | Locked: %v\n",
						rid, lname, hname, key, lpass != "")
				}
				if lb.hostKey != "" && lb.hostKey != key {
					delete(hostRoom, lb.hostKey)
				}
				lb.hostAddr = clientAddr
				lb.hostKey = key
				lb.hostName = hname
				lb.name = lname
				lb.pass = lpass
				lb.playerCount = cnt
				lb.playersText = plist
				lb.lastSeen = now
				hostRoom[key] = rid
			}
			mu.Unlock()
			continue
		}

		// 4. Host Disconnect ("VCHD\troomID")
		if n >= 4 && string(buf[:4]) == "VCHD" {
			if rid, ok := hostRoom[key]; ok {
				fmt.Printf("[CLOSE LOBBY] %s closed by Host\n", rid)
				deleteLobby(rid)
			}
			mu.Unlock()
			continue
		}

		// 5. Guest Bind to Room ("VCJG\troomID\tpass")
		if n >= 5 && string(buf[:5]) == "VCJG\t" {
			parts := strings.SplitN(string(buf[5:n]), "\t", 2)
			rid := parts[0]
			pass := ""
			if len(parts) > 1 {
				pass = parts[1]
			}
			if lb, ok := lobbies[rid]; ok && (lb.pass == "" || lb.pass == pass) {
				if oldRid, had := guestRoom[key]; had && oldRid != rid {
					if oldLb, ok2 := lobbies[oldRid]; ok2 {
						delete(oldLb.guests, key)
					}
				}
				if _, exists := lb.guests[key]; !exists && len(lb.guests) < MAX_GUESTS {
					lb.guests[key] = &Guest{addr: clientAddr, lastSeen: now}
					guestRoom[key] = rid
					fmt.Printf("[JOIN] %s joined lobby %s (%s)\n", key, rid, lb.name)
				} else if g, exists := lb.guests[key]; exists {
					g.lastSeen = now
					guestRoom[key] = rid
				}
			}
			mu.Unlock()
			continue
		}

		// 6. Host -> Guest in their lobby ("REL" + 4B IP + 2B Port + payload)
		if rid, isHost := hostRoom[key]; isHost && n > 9 && buf[0] == 'R' && buf[1] == 'E' && buf[2] == 'L' {
			if lb, ok := lobbies[rid]; ok {
				targetIP := fmt.Sprintf("%d.%d.%d.%d", buf[3], buf[4], buf[5], buf[6])
				targetPort := binary.BigEndian.Uint16(buf[7:9])
				targetKey := fmt.Sprintf("%s:%d", targetIP, targetPort)
				if g, ok2 := lb.guests[targetKey]; ok2 {
					conn.WriteToUDP(buf[9:n], g.addr)
				}
			}
			mu.Unlock()
			continue
		}

		// 7. Guest -> Host of their bound lobby
		if rid, ok := guestRoom[key]; ok {
			if lb, ok2 := lobbies[rid]; ok2 && lb.hostAddr != nil {
				if g, ok3 := lb.guests[key]; ok3 {
					g.lastSeen = now
				}
				ip4 := clientAddr.IP.To4()
				if ip4 != nil && n+9 <= len(pkt) {
					pkt[0], pkt[1], pkt[2] = 'R', 'E', 'L'
					copy(pkt[3:7], ip4)
					binary.BigEndian.PutUint16(pkt[7:9], uint16(clientAddr.Port))
					copy(pkt[9:9+n], buf[:n])
					conn.WriteToUDP(pkt[:9+n], lb.hostAddr)
				}
			}
		}

		mu.Unlock()
	}
}
