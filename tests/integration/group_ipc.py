#!/usr/bin/env python3
"""Privileged fixture runner only. Daemon and clients use distinct non-root UIDs.
No user/group accounts are created, no system service or production files edited.
"""
import grp
import json
import os
import pathlib
import pwd
import shutil
import stat
import subprocess
import sys
import tempfile
import time


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def absent_uid(uid):
    try:
        pwd.getpwuid(uid)
        return False
    except KeyError:
        return True


def absent_gid(gid):
    try:
        grp.getgrgid(gid)
        return False
    except KeyError:
        return True


def run():
    require(os.geteuid() == 0, 'Run only this isolated fixture via sudo; daemon never runs as root')
    require(len(sys.argv) == 4, 'group_ipc.py DAEMON CLI CATALOG_ROOT')
    daemon, cli, catalog = map(pathlib.Path, sys.argv[1:])
    ids = [i for i in range(61000, 62000) if absent_uid(i)]
    gids = [i for i in range(61000, 62000) if absent_gid(i)]
    require(len(ids) >= 3 and len(gids) >= 1, 'No unused numeric fixture identities')
    owner, allowed, denied = ids[:3]
    group = gids[0]
    setpriv = shutil.which('setpriv')
    require(setpriv, 'setpriv required (util-linux)')
    def user(uid, *args):
        return [setpriv, f'--reuid={uid}', f'--regid={group}', '--clear-groups', '--no-new-privs', *map(str,args)]
    with tempfile.TemporaryDirectory(prefix='qxg-group-') as name:
        root = pathlib.Path(name); root.chmod(0o755)
        for src, dst in [(daemon, root/'gatewayd'),(cli,root/'gatewayctl')]:
            shutil.copyfile(src,dst);dst.chmod(0o755)
        require(not any(path.is_symlink() for path in catalog.rglob('*')), 'Catalog symlinks not allowed in privileged fixture')
        shutil.copytree(catalog,root/'exchanges',symlinks=True)
        for path in (root/'exchanges').rglob('*'):
            if path.is_file():path.chmod(0o644)
            elif path.is_dir():path.chmod(0o755)
        ipc=root/'ipc';ipc.mkdir();os.chown(ipc,owner,group);ipc.chmod(0o750)
        config=root/'private';config.mkdir();os.chown(config,owner,group);config.chmod(0o700)
        policy=config/'access.json';sock=ipc/'gateway.sock'
        policy.write_text(json.dumps({'accounts':[],'account_refs':[],'credentials':[],
            'local_group':{'gid':group,'allowed_uids':[owner,allowed]},'remote':None,
            'principals':[{'id':'owner','uid':owner,'admin':True,'grants':[]},
                          {'id':'allowed','uid':allowed,'grants':[]},
                          {'id':'denied','uid':denied,'grants':[]}]}))
        os.chown(policy,owner,group);policy.chmod(0o600)
        p=subprocess.Popen(user(owner,root/'gatewayd','--serve',policy,'--catalog-root',root/'exchanges','--socket',sock),
            stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        def client(uid, server_uid=owner, server_gid=group, route='health'):
            return subprocess.run(user(uid,root/'gatewayctl','--socket',sock,'--server-uid',server_uid,
                '--server-gid',server_gid,route),capture_output=True,text=True,timeout=10)
        try:
            deadline=time.monotonic()+15
            while time.monotonic()<deadline:
                require(p.poll() is None,'daemon failed to start')
                if sock.exists():
                    ok=client(allowed)
                    if ok.returncode==0:break
                time.sleep(.1)
            else:raise RuntimeError('group IPC readiness not verified')
            require(json.loads(ok.stdout)['ready'],'allowed UID readiness')
            info=sock.stat();require(stat.S_IMODE(info.st_mode)==0o660 and info.st_uid==owner and info.st_gid==group,'socket owner/mode')
            require(client(owner).returncode==0,'owner access')
            require(client(denied).returncode!=0,'same group but unlisted UID must be denied')
            require(client(allowed,server_uid=denied).returncode!=0,'wrong expected peer UID accepted')
            require(client(allowed,server_gid=group+1).returncode!=0,'wrong expected peer GID accepted')
            require(client(allowed,route='reload').returncode!=0,'non-admin reload allowed')
        finally:
            if p.poll() is None:p.terminate()
            try:p.wait(timeout=35)
            except subprocess.TimeoutExpired:p.kill();p.wait();raise
            out,err=p.communicate()
            require(p.returncode==0,f'fixture daemon failed: {err[-2000:]}')
        require(not sock.exists(),'socket not removed')
    print('GROUP IPC PASSED: distinct non-root UID, same-GID denial, peer UID/GID, admin ACL, clean shutdown')

if __name__=='__main__':
    run()
