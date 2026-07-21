// Smoke test: the app boots to the pre-connect scan screen without a BLE adapter.
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/main.dart';

void main() {
  testWidgets('boots to scan prompt', (tester) async {
    await tester.pumpWidget(const QueenApp());
    expect(find.textContaining('Queen'), findsWidgets);
    expect(find.text('Scan'), findsOneWidget);
    // The global `bee` singleton starts a periodic peer-reaper Timer in its
    // constructor; cancel it before the test ends so it isn't left pending.
    bee.dispose();
  });
}
