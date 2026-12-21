"""Synthetic frames only. No files, Android package or device required."""
import unittest

from benchmark_present_stages import FIELDS, LABELS, summarize


def row(i, handoff, acquire=2, lag=6):
    start = handoff
    points = [start]
    for duration in (1, 2, 1, 1, 1, acquire, 2, 1, 1, lag):
        points.append(points[-1] + duration)
    return dict(zip(FIELDS, (str(t * 1000000) for t in points)), frame=str(i), window='1',
                display_period_ms='15', display_present_id=str(i+30),
                present_return_ns=str((points[-2]+1)*1000000))


class PresentStages(unittest.TestCase):
    def test_signed_changes(self):
        frames = [row(0, 100), row(1, 115), row(2, 131, acquire=8, lag=4)]
        frames[2]['display_period_ms'] = '20'
        # A blocking present can return after the frame has already been shown.
        frames[2]['present_return_ns'] = str(int(frames[2]['actual_present_ns'])+1000000)
        result = summarize('a', '0', frames)
        self.assertEqual(result['complete_pairs'], 1)
        self.assertEqual(result['low_1pct_fps'], 50.0)
        self.assertEqual(result['low_0_1pct_fps'], 50.0)
        self.assertEqual(result['low_1pct_sample_count'], 1)
        self.assertFalse(result['low_1pct_representative'])
        self.assertEqual(result['low_0_1pct_sample_count'], 1)
        self.assertFalse(result['low_0_1pct_representative'])
        self.assertEqual(result['handoff_ms'], 16.0)
        self.assertEqual(result['delta_acquire_ms'], 6.0)
        self.assertEqual(result['delta_to_display_ms'], -2.0)
        self.assertEqual(result['present_call_ms'], 5.0)
        self.assertEqual(result['average_display_fps'], 57.143)
        self.assertEqual(result['display_p95_ms'], 20.0)
        self.assertEqual(result['display_p99_ms'], 20.0)
        self.assertEqual(result['handoff_to_display_avg_ms'], 19.333333)
        self.assertEqual(result['handoff_to_display_p95_ms'], 22.0)
        self.assertEqual(result['handoff_to_display_p99_ms'], 22.0)
        self.assertEqual(sum(result['delta_'+k+'_ms'] for k in LABELS)+16, result['display_ms'])

    def test_missing_stage_keeps_the_original_tail(self):
        frames = [row(0, 100), row(1, 115), row(2, 140)]
        frames[2]['display_period_ms'] = '25'
        frames[2]['acquire_start_ns'] = ''
        result = summarize('a', '0', frames)
        self.assertEqual(result['low_1pct_fps'], 40.0)
        self.assertEqual(result['low_0_1pct_fps'], 40.0)
        self.assertEqual(result['complete_pairs'], 0)
        self.assertEqual(result['delta_acquire_ms'], '')
        self.assertEqual(result['average_display_fps'], 50.0)
        self.assertEqual(result['display_p95_ms'], 25.0)
        self.assertEqual(result['display_p99_ms'], 25.0)

    def test_window_and_id_gaps(self):
        frames = [row(i, 100+i*15) for i in range(6)]
        frames[1]['window'] = '0'
        frames[4]['display_present_id'] = '500'
        self.assertEqual(summarize('a', '0', frames)['display_pairs'], 1)

    def test_no_queue_sample_or_inverted_clock(self):
        for key, value in (('present_enqueued_ns', ''), ('acquire_end_ns', '1'),
                           ('present_return_ns', '1')):
            frames = [row(0, 100), row(1, 115)]
            frames[1][key] = value
            self.assertEqual(summarize('a', '0', frames)['complete_pairs'], 0)


if __name__ == '__main__':
    unittest.main()
