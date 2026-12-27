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

response db 0x1c, 1, 0, 0x20    ; reply NetFn, command, completion code, ID
red      db 63, 0, 0
green    db 0, 63, 0
blue     db 0, 0, 63
times 510-($-$$) db 0
dw 0xaa55
