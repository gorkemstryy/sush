#!/usr/bin/env python3
import os, pty, re, select, signal, sys, tempfile, time, struct, fcntl, termios

sush = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else './sush')
home = tempfile.mkdtemp()
open(home + '/.sushrc', 'w').write("PS1='P$?> '\n")
os.makedirs(home + '/My Folder')
open(home + '/unique_file.txt', 'w').write('file-content\n')

pid, fd = pty.fork()
if pid == 0:
    os.chdir(home)
    os.execve(sush, ['sush'], {'HOME': home, 'PATH': '/usr/bin:/bin', 'TERM': 'xterm', 'LANG': 'C.UTF-8'})
fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack('HHHH', 40, 120, 0, 0))

buf = ''
failed = 0

def clean(s):
    return re.sub(r'\x1b\[[0-9;?]*[ -/]*[@-~]', '', s).replace('\r', '')

def expect(pattern, name, timeout=4):
    global buf, failed
    end = time.time() + timeout
    while time.time() < end:
        m = re.search(pattern, clean(buf), re.S)
        if m:
            buf = ''
            print('ok  ', name)
            return True
        if select.select([fd], [], [], 0.05)[0]:
            try:
                buf += os.read(fd, 4096).decode('utf-8', 'replace')
            except OSError:
                break
    print('FAIL', name, repr(clean(buf)[-400:]))
    failed += 1
    buf = ''
    return False

def send(s, pause=0.05):
    os.write(fd, s.encode())
    time.sleep(pause)

expect(r'P0> ', 'prompt and rc file')
send('echo hello $((6*7))\r');            expect(r'\nhello 42\n.*P0> ', 'run command')
send('false\r');                          expect(r'P1> ', 'exit status in prompt')
send('echo abXd\x1b[D\x7fc\r');     expect(r'\nabcd\n.*P0> ', 'cursor movement and editing')
send('echo şğıİöç\x7f\r');                expect(r'\nşğıİö\n.*P0> ', 'UTF-8 (Turkish) editing')
send('sleep 30\r', 0.4); send('\x03');    expect(r'P130> ', 'Ctrl-C interrupts foreground job')
send('while true; do :; done\r', 0.4); send('\x03'); expect(r'P130> ', 'Ctrl-C breaks builtin loop')
send('echo discard\x03');                 expect(r'\^C\n.*P130> ', 'Ctrl-C cancels line')
send('sleep 30\r', 0.4); send('\x1a');    expect(r'\[1\]\+  Stopped    sleep 30.*P148> ', 'Ctrl-Z stops job')
send('jobs\r');                           expect(r'\[1\]  Stopped    sleep 30.*P0> ', 'jobs lists it')
send('bg\r');                             expect(r'sleep 30 &.*P0> ', 'bg resumes')
send('jobs\r');                           expect(r'Running    sleep 30.*P0> ', 'job is running')
send('fg\r', 0.4); send('\x03');          expect(r'sleep 30.*P130> ', 'fg then Ctrl-C')
send('jobs; echo end\r');                 expect(r'\nend\n.*P0> ', 'job table is empty')
send('cat | tr a-z A-Z\r', 0.3); send('abc\r', 0.3); expect(r'ABC', 'interactive pipeline owns the terminal')
send('\x1a');                             expect(r'Stopped.*P148> ', 'Ctrl-Z stops a pipeline')
send('fg\r', 0.3); send('xyz\r', 0.3);    expect(r'XYZ', 'fg restores pipeline')
send('\x04');                             expect(r'P0> ', 'Ctrl-D ends cat')
send('sleep 0.2 &\r', 0.6);               expect(r'\[1\] \d+.*P0> ', 'background job starts')
send('\r');                               expect(r'Done    sleep 0.2.*P0> ', 'completion notice')
send('cat uni\t\r');                      expect(r'file-content.*P0> ', 'Tab completes file')
send('cd My\t\r');                        expect(r'P0> ', 'Tab completes folder with space')
send('pwd\r');                            expect(r'/My Folder\n.*P0> ', 'cd into it')
send('cd\r');                             expect(r'P0> ', 'cd home')
send('unali\t -a\r');                     expect(r'P0> ', 'Tab completes command')
send('echo history-marker\r');            expect(r'P0> ', 'history seed')
send('echo other\r');                     expect(r'P0> ', 'history seed 2')
send('echo hist\x1b[A\r');                expect(r'\nhistory-marker\n.*P0> ', 'Up searches by prefix')
send('echo oth\x1b[C\r');                 expect(r'\nother\n.*P0> ', 'Right accepts suggestion')
send('\x12marker\r');                     expect(r'\nhistory-marker\n.*P0> ', 'Ctrl-R search')
send('!!\r');                             expect(r'\nhistory-marker\n.*P0> ', '!! repeats')
send('for i in 1 2\r'); send('do echo n$i\r'); send('done\r'); expect(r'\nn1\nn2\n.*P0> ', 'multi-line command')
send('\x1b[200~echo p1\necho p2\x1b[201~', 0.2); send('\r'); expect(r'\np1\np2\n.*P0> ', 'bracketed paste')
send('echo ' + 'w' * 200 + ' END\r');     expect(r'\nw{200} END\n.*P0> ', 'line wider than terminal')
send('nosuchcmd\r');                      expect(r'command not found.*P127> ', 'unknown command')
send('echo )\r');                         expect(r'syntax error.*P2> ', 'syntax error keeps shell alive')
send('read -p "name? " n; echo "hi $n"\r', 0.2); send('dunya\r'); expect(r'\nhi dunya\n.*P0> ', 'read builtin')
send('echo $(sleep 30)\r', 0.4); send('\x03'); expect(r'P130> ', 'Ctrl-C during command substitution')
send('exit 0\r')
_, status = os.waitpid(pid, 0)
print('ok   exit' if status == 0 else f'FAIL exit status {status}')
saved = open(home + '/.sush_history').read()
if 'history-marker' not in saved:
    print('FAIL history file'); failed += 1
print('failures:', failed)
sys.exit(1 if failed or status else 0)
