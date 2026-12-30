"""The tests, in this order; each builds on the program and the accounts the first
ones set up. python3 run.py [part of a name ...]"""
import sys
sys.dont_write_bytecode = True
import kit, world
import t1_start, t2_acting, t3_writing, t4_sorting, t5_plans, t6_trouble

names = sys.argv[1:]
if names:  # the accounts are always needed
    names = ["two_accounts"] + names
code = kit.run(names)
world.end()
sys.exit(code)
