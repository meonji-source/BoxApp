cmake_minimum_required(VERSION 3.22)
project(probe)
add_library(probe SHARED probe.c)
add_library(boxpty SHARED pty.c)
