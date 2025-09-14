CXX := g++
CXXFLAGS := -std=gnu++17 -O2 -Wall -Wextra -pedantic

all: btree

btree: btree.cpp
	$(CXX) $(CXXFLAGS) -o btree btree.cpp

clean:
	rm -f btree *.o *.db *.idx *.txt
