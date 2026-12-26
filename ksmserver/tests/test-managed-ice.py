#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run with a built ksmserver and xsmp-client in a private Linux /tmp and net namespace.

Build the client with: cc xsmp-client.c $(pkg-config --cflags --libs sm) -o xsmp-client
"""
import contextlib
import os
from pathlib import Path
import resource
import socket
import stat
import subprocess as sp
import sys
import tempfile
import time


def wait_until(test, server):
    for _ in range(200):
        if server.poll() is not None:
            raise RuntimeError(f'ksmserver exited early: {server.returncode}')
        if test():
            return
        time.sleep(.025)
    raise RuntimeError('timed out waiting for ICE endpoints')


def exercise(ksmserver, client, root, address):
    endpoint, authority = root / 'ksmserver.sock', root / 'ICEauthority'
    runtime = root / 'runtime'
    runtime.mkdir(mode=0o700)
    env = {'HOME': str(root), 'PATH': '/usr/bin', 'LANG': 'C.UTF-8', 'DISPLAY': ':64',
           'XDG_RUNTIME_DIR': str(runtime), 'XDG_CONFIG_HOME': str(root / 'config'),
           'DBUS_SESSION_BUS_ADDRESS': address, 'KDE_DEBUG': '1', 'QT_FORCE_STDERR_LOGGING': '1'}
    ice_address = f'unix/{socket.gethostname()}:{endpoint}'
    command = [ksmserver, '--ice-address', ice_address, '--ice-authority', authority]

    def authenticate(address, cookie, expected=True):
        result = sp.run([client], env=env | {'SESSION_MANAGER': address, 'ICEAUTHORITY': str(cookie)},
                        capture_output=True, text=True, timeout=5)
        assert (result.returncode == 0) == expected, result.stderr

    @contextlib.contextmanager
    def server(argv):
        process = sp.Popen(argv, env=env)
        try:
            yield process
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except sp.TimeoutExpired:
                    process.kill()
                    process.wait()
                    raise

    socket_target, cookie_target = root / 'socket-target', root / 'cookie-target'
    socket_target.write_text('leave socket target alone')
    cookie_target.write_text('leave cookie target alone')
    endpoint.symlink_to(socket_target)
    authority.symlink_to(cookie_target)
    with server(command) as process:
        wait_until(lambda: endpoint.is_socket() and authority.is_file() and not authority.is_symlink(), process)
        assert not endpoint.is_symlink()
        assert stat.S_IMODE(authority.stat().st_mode) == 0o600
        assert socket_target.read_text() == 'leave socket target alone'
        assert cookie_target.read_text() == 'leave cookie target alone'
        authenticate(ice_address, cookie_target, expected=False)
        authenticate(ice_address, authority)
        old_cookies = authority.read_bytes()
        process.kill()
        process.wait(timeout=5)
    assert endpoint.is_socket() and authority.is_file()
    with server(command) as process:
        wait_until(lambda: authority.is_file() and authority.read_bytes() != old_cookies, process)
        authenticate(ice_address, authority)
        process.terminate()
        assert process.wait(timeout=5) == 0
    assert not endpoint.exists() and not authority.exists()

    for collision in (endpoint, authority):
        collision.mkdir()
        marker = collision / 'do-not-remove'
        marker.touch()
        result = sp.run(command, env=env, capture_output=True, text=True, timeout=5)
        assert result.returncode != 0 and marker.is_file(), result.stderr
        assert ('Could not replace managed ICE socket' if collision == endpoint else
                'Could not publish managed ICEAuthority file') in result.stderr, result.stderr
        assert not list(root.glob('ICEauthority.*'))
        marker.unlink()
        collision.rmdir()

    with server([ksmserver]) as process:
        discovery = runtime / 'KSMserver__64'
        try:
            wait_until(lambda: discovery.is_file() and len(discovery.read_text().splitlines()) == 2, process)
        except RuntimeError as error:
            raise RuntimeError(f'{error}; runtime entries: {list(runtime.iterdir())}') from error
        (stock_authority,) = runtime.glob('iceauth_*')
        stock_address = discovery.read_text().splitlines()[0]
        assert stock_address != ice_address
        authenticate(stock_address, stock_authority)
        process.terminate()
        assert process.wait(timeout=5) == 0
    assert not endpoint.exists() and not authority.exists()


def main():
    ksmserver, client = [Path(arg).resolve(strict=True) for arg in sys.argv[1:]]
    # Do not test stock ICE with a shared /tmp/.ICE-unix directory.
    assert os.path.ismount('/tmp') and {name for _, name in socket.if_nameindex()} == {'lo'}
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    with tempfile.TemporaryDirectory(prefix='ksm-ice-', dir='/tmp') as directory:
        root = Path(directory)
        config = root / 'bus.conf'
        config.write_text('''<busconfig><type>session</type><auth>EXTERNAL</auth>
<listen>unix:tmpdir=/tmp</listen><policy context="default"><allow own="*"/>
<allow send_destination="*"/><allow receive_sender="*"/></policy></busconfig>''')
        with sp.Popen(['dbus-daemon', f'--config-file={config}', '--nofork', '--nopidfile', '--print-address=1',
                       f'--address=unix:path={root}/bus'], stdout=sp.PIPE, text=True) as bus:
            try:
                address = bus.stdout.readline().strip()
                assert address
                exercise(ksmserver, client, root, address)
            finally:
                bus.terminate()
    print('Managed and native ICE/XSMP connection, authentication and endpoint replacement passed')


if __name__ == '__main__':
    main()
