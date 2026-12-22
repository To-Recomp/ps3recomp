// Decoder of the RSX command FIFO (PFIFO). The FIFO is a stream of big endian 32 bit words in the io address space of the RSX; every
// word is either a method header followed by its arguments, a jump, a call or a return.
//
//   header word               meaning
//   0x00000000                no-op
//   0x20000000 | offset       old style jump to `offset` (bits 2..28)
//   offset | 0x1              new style (long) jump to `offset` (bits 2..31)
//   offset | 0x2              call: pushes the address after this word, continues at `offset` (bits 2..28)
//   0x00020000                return
//   count << 18 | method      count arguments follow; method = bits 2..15 (bits 13..15 are the sub channel, which selects the object
//                             class); bit 30 set: non-incrementing (every argument goes to the same method)
// A word with other bits set is not a command: it is reported and skipped.
#pragma once
#include <string>
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt::rsx {

class FifoMemory {
 public:
  virtual ~FifoMemory() = default;
  // Big endian word at io offset `off`; false when the address is not mapped.
  virtual bool read32(u32 off, u32& value) = 0;
};

class FifoSink {
 public:
  virtual ~FifoSink() = default;
  // `method` is the byte offset in the 16 bit method space (sub channel in bits 13..15); `value` the argument; `index`/`count` the position
  // of the argument inside its command (for ranged methods).
  virtual void method(u32 method, u32 value) = 0;
  // Called after every complete command with the new get pointer.
  virtual void advanced(u32 get) = 0;
  // The current value of `put` (re-read between commands: the guest keeps writing it).
  virtual u32 put() = 0;
  // A word that is neither a header nor a valid command.
  virtual void invalid(u32 word, u32 at) = 0;
  // Polled between commands so a stalled FIFO can be stopped.
  virtual bool stop_requested() = 0;
};

class FifoParser {
 public:
  FifoParser(FifoMemory& mem, FifoSink& sink) : mem_(mem), sink_(sink) {}
  u32 get = 0;
  // Executes commands until get == put (or stop is requested). Returns false and sets `err` on an access to unmapped memory.
  bool run(std::string& err);
  // Number of words still to be read for the command being executed is not tracked across calls: run() always finishes a command.
  size_t call_depth() const { return stack_.size(); }

 private:
  FifoMemory& mem_;
  FifoSink& sink_;
  std::vector<u32> stack_;
};

}  // namespace ps3rt::rsx
