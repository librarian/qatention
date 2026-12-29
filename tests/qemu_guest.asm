; Boot sector for the disposable QEMU guest. VGA stays red unless the IPMI
; Get Device ID response matches our simulated BMC. Space turns green to blue.
bits 16
org 0x7c00
%define DATA 0xca2
%define STATUS 0xca3

    cli
    xor ax, ax
    mov ss, ax
    mov sp, 0x7c00
    mov ds, ax
    sti
    mov ax, 0x13
    int 0x10
    mov ax, 0xa000
    mov es, ax
    xor di, di
    mov cx, 320*200
    mov al, 1
    cld
    rep stosb
    mov si, red
    call palette

    ; KCS Write Start, Application NetFn, Write End, Get Device ID.
    mov dx, STATUS
    mov al, 0x61
    out dx, al
    call wait_ibf
    dec dx
    in al, dx
    mov al, 0x18
    out dx, al
    inc dx
    call wait_ibf
    dec dx
    in al, dx
    inc dx
    mov al, 0x62
    out dx, al
    call wait_ibf
    dec dx
    in al, dx
    mov al, 1
    out dx, al
    inc dx

    mov si, response
    mov cx, 4
.read:
    call wait_ibf
    in al, dx
    test al, 1
    jz .read
    dec dx
    in al, dx
    cmp al, [si]
    jne halt
    inc si
    mov al, 0x68                 ; KCS Read Byte
    out dx, al
    inc dx
    loop .read

    mov si, green
    call palette
.key:
    xor ah, ah
    int 0x16
    cmp al, ' '
    jne .key
    mov si, blue
    call palette
.text_key:
    xor ah, ah
    int 0x16
    cmp al, ' '
    jne .text_key
    mov ax, 3                   ; BIOS 80x25 text mode
    int 0x10
    mov ah, 1                   ; Hide blinking cursor for stable OCR
    mov cx, 0x2000
    int 0x10
    mov si, message
    mov bx, 7
.print:
    lodsb
    test al, al
    jz keyboard
    mov ah, 0x0e
    int 0x10
    jmp .print
; Only the agent bridge sends these keys. BIOS translates PS/2 scan codes.
keyboard:
    mov si, expected
    mov cx, 3
.next:
    xor ah, ah
    int 0x16
    cmp al, [si]
    jne halt
    inc si
    loop .next
    cli                         ; Poll the auxiliary port without BIOS IRQs
    mov al, 0xa8
    out 0x64, al
    mov al, 0xd4
    out 0x64, al
    mov al, 0xf4                ; Enable PS/2 mouse reporting
    out 0x60, al
    call mouse_byte
    cmp al, 0xfa
    jne halt
    mov al, 'K'
    out 0xe9, al
    xor bx, bx                  ; Mouse starts at (0,0) in the test bridge
.motion:
    call mouse_byte
    mov dl, al
    call mouse_byte
    add bl, al
    call mouse_byte
    sub bh, al                  ; PS/2 positive Y points up
    test dl, 1
    jz .motion
    cmp bl, 18                  ; Inside "System" at row 1, columns 2..7
    jb halt
    cmp bl, 72
    jae halt
    cmp bh, 16
    jb halt
    cmp bh, 32
    jae halt
    call mouse_byte
    test al, 7                  ; All buttons released
    jnz halt
    call mouse_byte
    call mouse_byte
    mov al, 'M'
    out 0xe9, al
    jmp halt

mouse_byte:
    in al, 0x64
    test al, 1
    jz mouse_byte
    test al, 0x20
    in al, 0x60
    jz mouse_byte               ; Ignore a trailing keyboard break code
    ret

expected db 'ok', 13
halt:
    cli
    hlt
    jmp halt

wait_ibf:
    in al, dx
    test al, 2
    jnz wait_ibf
    ret

palette:
    mov dx, 0x3c8
    mov al, 1
    out dx, al
    inc dx
    mov cx, 3
    rep outsb
    ret

message db 13, 10, '  System ready', 13, 10, '  Console login:', 0
response db 0x1c, 1, 0, 0x20    ; reply NetFn, command, completion code, ID
red      db 63, 0, 0
green    db 0, 63, 0
blue     db 0, 0, 63
times 510-($-$$) db 0
dw 0xaa55
