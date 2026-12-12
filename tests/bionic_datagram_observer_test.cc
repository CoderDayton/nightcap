#include "compat/bionic_socket_runtime.h"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <string>
#include <vector>

namespace {

struct Observed {
  bool outgoing = false;
  std::uint16_t peer_port = 0;
  ssize_t bytes = 0;
  std::string call;
  int first_byte = -2;
};

std::vector<Observed>* g_observed = nullptr;

void Record(bool outgoing, const sockaddr* peer, socklen_t peer_length,
            ssize_t bytes, const char* call, int first_byte) {
  Observed observed;
  observed.outgoing = outgoing;
  observed.bytes = bytes;
  observed.call = call;
  observed.first_byte = first_byte;
  if (peer != nullptr && peer_length >= sizeof(sockaddr_in) &&
      peer->sa_family == AF_INET) {
    observed.peer_port =
        ntohs(reinterpret_cast<const sockaddr_in*>(peer)->sin_port);
  }
  g_observed->push_back(observed);
}

int BoundUdpSocket(sockaddr_in* address) {
  const int socket_fd = socket(AF_INET, SOCK_DGRAM, 0);
  address->sin_family = AF_INET;
  address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address->sin_port = 0;
  bind(socket_fd, reinterpret_cast<sockaddr*>(address), sizeof(*address));
  socklen_t length = sizeof(*address);
  getsockname(socket_fd, reinterpret_cast<sockaddr*>(address), &length);
  return socket_fd;
}

TEST(BionicDatagramObserverTest, ReportsEachDatagramWithItsPeer) {
  std::vector<Observed> observed;
  g_observed = &observed;
  sockaddr_in client_address{};
  sockaddr_in server_address{};
  const int client = BoundUdpSocket(&client_address);
  const int server = BoundUdpSocket(&server_address);
  ASSERT_GE(client, 0);
  ASSERT_GE(server, 0);

  mocktail_bionic_set_datagram_observer(&Record);
  const char payload[54] = {};
  ASSERT_EQ(mocktail_bionic_sendto(
                client, payload, sizeof(payload), 0,
                reinterpret_cast<const sockaddr*>(&server_address),
                sizeof(server_address)),
            54);
  char buffer[128];
  sockaddr_in from{};
  socklen_t from_length = sizeof(from);
  ASSERT_EQ(recvfrom(server, buffer, sizeof(buffer), 0,
                     reinterpret_cast<sockaddr*>(&from), &from_length),
            54);
  ASSERT_EQ(sendto(server, payload, 20, 0, reinterpret_cast<sockaddr*>(&from),
                   from_length),
            20);
  from_length = sizeof(from);
  ASSERT_EQ(mocktail_bionic_recvfrom(client, buffer, sizeof(buffer), 0,
                                     reinterpret_cast<sockaddr*>(&from),
                                     &from_length),
            20);
  mocktail_bionic_set_datagram_observer(nullptr);
  ASSERT_EQ(mocktail_bionic_sendto(
                client, payload, 8, 0,
                reinterpret_cast<const sockaddr*>(&server_address),
                sizeof(server_address)),
            8);

  ASSERT_EQ(observed.size(), 2U);
  EXPECT_TRUE(observed[0].outgoing);
  EXPECT_EQ(observed[0].peer_port, ntohs(server_address.sin_port));
  EXPECT_EQ(observed[0].bytes, 54);
  EXPECT_FALSE(observed[1].outgoing);
  EXPECT_EQ(observed[1].peer_port, ntohs(server_address.sin_port));
  EXPECT_EQ(observed[1].bytes, 20);
  close(client);
  close(server);
  g_observed = nullptr;
}

TEST(BionicDatagramObserverTest, FortifiedSendtoIsObserved) {
  std::vector<Observed> observed;
  g_observed = &observed;
  sockaddr_in client_address{};
  sockaddr_in server_address{};
  const int client = BoundUdpSocket(&client_address);
  const int server = BoundUdpSocket(&server_address);
  ASSERT_GE(client, 0);
  ASSERT_GE(server, 0);

  mocktail_bionic_set_datagram_observer(&Record);
  const char payload[54] = {};
  ASSERT_EQ(mocktail_bionic_sendto_chk(
                client, payload, sizeof(payload), sizeof(payload), 0,
                reinterpret_cast<const sockaddr*>(&server_address),
                sizeof(server_address)),
            54);
  mocktail_bionic_set_datagram_observer(nullptr);

  ASSERT_EQ(observed.size(), 1U);
  EXPECT_TRUE(observed[0].outgoing);
  EXPECT_EQ(observed[0].peer_port, ntohs(server_address.sin_port));
  EXPECT_EQ(observed[0].bytes, 54);
  close(client);
  close(server);
  g_observed = nullptr;
}

struct Pair {
  int client = -1;
  int server = -1;
  sockaddr_in client_address{};
  sockaddr_in server_address{};

  Pair() {
    client = BoundUdpSocket(&client_address);
    server = BoundUdpSocket(&server_address);
  }
  ~Pair() {
    close(client);
    close(server);
  }
  std::uint16_t ServerPort() const { return ntohs(server_address.sin_port); }
};

class Observing : public ::testing::Test {
 protected:
  void SetUp() override {
    g_observed = &observed_;
    mocktail_bionic_set_datagram_observer(&Record);
  }
  void TearDown() override {
    mocktail_bionic_set_datagram_observer(nullptr);
    g_observed = nullptr;
  }
  std::vector<Observed> observed_;
};

TEST_F(Observing, SendmsgAndRecvmsgAreObservedWithTheirPeer) {
  Pair pair;
  char payload[30] = {};
  iovec out{payload, sizeof(payload)};
  msghdr send_message{};
  send_message.msg_name = &pair.server_address;
  send_message.msg_namelen = sizeof(pair.server_address);
  send_message.msg_iov = &out;
  send_message.msg_iovlen = 1;
  ASSERT_EQ(mocktail_bionic_sendmsg(pair.client, &send_message, 0), 30);
  ASSERT_EQ(sendto(pair.server, payload, 12, 0,
                   reinterpret_cast<sockaddr*>(&pair.client_address),
                   sizeof(pair.client_address)),
            12);

  char buffer[64];
  iovec in{buffer, sizeof(buffer)};
  sockaddr_in from{};
  msghdr receive_message{};
  receive_message.msg_name = &from;
  receive_message.msg_namelen = sizeof(from);
  receive_message.msg_iov = &in;
  receive_message.msg_iovlen = 1;
  ASSERT_EQ(mocktail_bionic_recvmsg(pair.client, &receive_message, 0), 12);

  ASSERT_EQ(observed_.size(), 2U);
  EXPECT_TRUE(observed_[0].outgoing);
  EXPECT_EQ(observed_[0].peer_port, pair.ServerPort());
  EXPECT_EQ(observed_[0].bytes, 30);
  EXPECT_EQ(observed_[0].call, "sendmsg");
  EXPECT_FALSE(observed_[1].outgoing);
  EXPECT_EQ(observed_[1].peer_port, pair.ServerPort());
  EXPECT_EQ(observed_[1].bytes, 12);
  EXPECT_EQ(observed_[1].call, "recvmsg");
}

TEST_F(Observing, BatchedCallsReportEachMessage) {
  Pair pair;
  char first[10] = {};
  char second[20] = {};
  iovec out[2] = {{first, sizeof(first)}, {second, sizeof(second)}};
  mmsghdr sends[2] = {};
  for (int i = 0; i < 2; ++i) {
    sends[i].msg_hdr.msg_name = &pair.server_address;
    sends[i].msg_hdr.msg_namelen = sizeof(pair.server_address);
    sends[i].msg_hdr.msg_iov = &out[i];
    sends[i].msg_hdr.msg_iovlen = 1;
  }
  ASSERT_EQ(mocktail_bionic_sendmmsg(pair.client, sends, 2, 0), 2);
  char buffer[64];
  for (int i = 0; i < 2; ++i) {
    ASSERT_GT(recv(pair.server, buffer, sizeof(buffer), 0), 0);
  }
  ASSERT_EQ(sendto(pair.server, first, 7, 0,
                   reinterpret_cast<sockaddr*>(&pair.client_address),
                   sizeof(pair.client_address)),
            7);
  ASSERT_EQ(sendto(pair.server, second, 9, 0,
                   reinterpret_cast<sockaddr*>(&pair.client_address),
                   sizeof(pair.client_address)),
            9);

  char receive_buffers[2][64];
  iovec in[2] = {{receive_buffers[0], 64}, {receive_buffers[1], 64}};
  sockaddr_in from[2] = {};
  mmsghdr receives[2] = {};
  for (int i = 0; i < 2; ++i) {
    receives[i].msg_hdr.msg_name = &from[i];
    receives[i].msg_hdr.msg_namelen = sizeof(from[i]);
    receives[i].msg_hdr.msg_iov = &in[i];
    receives[i].msg_hdr.msg_iovlen = 1;
  }
  ASSERT_EQ(mocktail_bionic_recvmmsg(pair.client, receives, 2, MSG_WAITFORONE,
                                     nullptr),
            2);

  ASSERT_EQ(observed_.size(), 4U);
  EXPECT_EQ(observed_[0].bytes, 10);
  EXPECT_EQ(observed_[1].bytes, 20);
  EXPECT_EQ(observed_[2].bytes, 7);
  EXPECT_EQ(observed_[3].bytes, 9);
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(observed_[i].outgoing, i < 2);
    EXPECT_EQ(observed_[i].peer_port, pair.ServerPort());
    EXPECT_EQ(observed_[i].call, i < 2 ? "sendmmsg" : "recvmmsg");
  }
}

TEST_F(Observing, AConnectedUdpSocketReportsItsPeer) {
  Pair pair;
  ASSERT_EQ(connect(pair.client, reinterpret_cast<sockaddr*>(&pair.server_address),
                    sizeof(pair.server_address)),
            0);
  char payload[16] = {};
  ASSERT_EQ(mocktail_bionic_sendto(pair.client, payload, 16, 0, nullptr, 0), 16);
  iovec out{payload, 5};
  msghdr send_message{};
  send_message.msg_iov = &out;
  send_message.msg_iovlen = 1;
  ASSERT_EQ(mocktail_bionic_sendmsg(pair.client, &send_message, 0), 5);
  for (int i = 0; i < 2; ++i) {
    ASSERT_EQ(sendto(pair.server, payload, 11, 0,
                     reinterpret_cast<sockaddr*>(&pair.client_address),
                     sizeof(pair.client_address)),
              11);
  }

  char buffer[64];
  ASSERT_EQ(mocktail_bionic_recvfrom(pair.client, buffer, sizeof(buffer), 0,
                                     nullptr, nullptr),
            11);
  iovec in{buffer, sizeof(buffer)};
  msghdr receive_message{};
  receive_message.msg_iov = &in;
  receive_message.msg_iovlen = 1;
  ASSERT_EQ(mocktail_bionic_recvmsg(pair.client, &receive_message, 0), 11);

  ASSERT_EQ(observed_.size(), 4U);
  for (const Observed& seen : observed_) {
    EXPECT_EQ(seen.peer_port, pair.ServerPort()) << seen.call;
  }
  EXPECT_EQ(observed_[0].call, "sendto");
  EXPECT_EQ(observed_[1].call, "sendmsg");
  EXPECT_EQ(observed_[2].call, "recvfrom");
  EXPECT_FALSE(observed_[2].outgoing);
  EXPECT_EQ(observed_[3].call, "recvmsg");
}

TEST_F(Observing, EachPacketsFirstByteReachesTheObserver) {
  Pair pair;
  unsigned char payload[24] = {0x5A};
  iovec out{payload, sizeof(payload)};
  msghdr send_message{};
  send_message.msg_name = &pair.server_address;
  send_message.msg_namelen = sizeof(pair.server_address);
  send_message.msg_iov = &out;
  send_message.msg_iovlen = 1;
  ASSERT_EQ(mocktail_bionic_sendmsg(pair.client, &send_message, 0), 24);
  ASSERT_EQ(mocktail_bionic_sendto(
                pair.client, "\x61rest", 5, 0,
                reinterpret_cast<const sockaddr*>(&pair.server_address),
                sizeof(pair.server_address)),
            5);
  const unsigned char reply[3] = {0x41, 1, 2};
  for (int i = 0; i < 2; ++i) {
    ASSERT_EQ(sendto(pair.server, reply, sizeof(reply), 0,
                     reinterpret_cast<sockaddr*>(&pair.client_address),
                     sizeof(pair.client_address)),
              3);
  }
  ASSERT_EQ(sendto(pair.server, reply, 0, 0,
                   reinterpret_cast<sockaddr*>(&pair.client_address),
                   sizeof(pair.client_address)),
            0);

  char buffer[64];
  sockaddr_in from{};
  socklen_t from_length = sizeof(from);
  ASSERT_EQ(mocktail_bionic_recvfrom(pair.client, buffer, sizeof(buffer), 0,
                                     reinterpret_cast<sockaddr*>(&from), &from_length),
            3);
  iovec in{buffer, sizeof(buffer)};
  mmsghdr receives[2] = {};
  sockaddr_in names[2] = {};
  char second[64];
  iovec in_second{second, sizeof(second)};
  receives[0].msg_hdr.msg_name = &names[0];
  receives[0].msg_hdr.msg_namelen = sizeof(names[0]);
  receives[0].msg_hdr.msg_iov = &in;
  receives[0].msg_hdr.msg_iovlen = 1;
  receives[1].msg_hdr.msg_name = &names[1];
  receives[1].msg_hdr.msg_namelen = sizeof(names[1]);
  receives[1].msg_hdr.msg_iov = &in_second;
  receives[1].msg_hdr.msg_iovlen = 1;
  ASSERT_EQ(mocktail_bionic_recvmmsg(pair.client, receives, 2, MSG_WAITFORONE, nullptr), 2);

  ASSERT_EQ(observed_.size(), 5U);
  EXPECT_EQ(observed_[0].first_byte, 0x5A);
  EXPECT_EQ(observed_[1].first_byte, 0x61);
  EXPECT_EQ(observed_[2].first_byte, 0x41);
  EXPECT_EQ(observed_[3].first_byte, 0x41);
  EXPECT_EQ(observed_[4].first_byte, -1) << "an empty datagram has no first byte";
}

TEST_F(Observing, AConnectedTcpSocketIsNotReported) {
  const int listener = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  ASSERT_EQ(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
  socklen_t length = sizeof(address);
  getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
  ASSERT_EQ(listen(listener, 1), 0);
  const int client = socket(AF_INET, SOCK_STREAM, 0);
  ASSERT_EQ(connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
  const int accepted = accept(listener, nullptr, nullptr);
  ASSERT_GE(accepted, 0);

  char payload[8] = {};
  ASSERT_EQ(mocktail_bionic_sendto(client, payload, 8, 0, nullptr, 0), 8);
  char buffer[16];
  ASSERT_EQ(mocktail_bionic_recvfrom(accepted, buffer, sizeof(buffer), 0,
                                     nullptr, nullptr),
            8);
  EXPECT_TRUE(observed_.empty());
  close(accepted);
  close(client);
  close(listener);
}

TEST(BionicDatagramObserverTest, FailedCallsReportNothingAndKeepErrno) {
  std::vector<Observed> observed;
  g_observed = &observed;
  mocktail_bionic_set_datagram_observer(&Record);
  char buffer[8];
  errno = 0;
  EXPECT_EQ(mocktail_bionic_recvfrom(-1, buffer, sizeof(buffer), 0, nullptr,
                                     nullptr),
            -1);
  EXPECT_EQ(errno, EBADF);
  mocktail_bionic_set_datagram_observer(nullptr);
  EXPECT_TRUE(observed.empty());
  g_observed = nullptr;
}

}
