import sys, threading
sys.argv = ['absint.py']
exec(open('/tmp/fr/absint.py').read().split("if __name__ == '__main__':")[0])
for x in os.environ['DPCS'].split(','):
    DEBUG[int(x)] = int(os.environ.get('DN', '6'))
def main():
    ai = AI(os.environ['PROG'])
    ai.run_once(80_000_000)
sys.setrecursionlimit(1000000); threading.stack_size(1 << 29)
t = threading.Thread(target=main); t.start(); t.join()
