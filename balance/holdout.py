"""Additional seed, excluded from tuning. No comparison against submissions."""
from measure import *
if __name__=='__main__':
    run('holdout',['V3'],list(it.product(['M','R','K','M48','G'],mix)),range(9),[857173],threads=5)
