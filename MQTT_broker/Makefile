CXX = g++
CXXFLAGS = -Wall -Wextra -std=c++17

TARGET = iniciar_broker
SRC = iniciar_broker.cpp

all: $(TARGET)

$(TARGET): $(SRC)
	$(CXX) $(CXXFLAGS) $(SRC) -o $(TARGET)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) meu_mosquitto.conf mosquitto.log