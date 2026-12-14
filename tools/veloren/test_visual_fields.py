import unittest
from check_v07_fields import score_sample,reference


def state():
    return {"objects":[{"uid":2,"class":"rat","bbox":[100,100,200,200],"depth":5,"alive":True}],"unknown_objects":[]}


def result(objects):
    return {"result":{"scene":{"objects":objects}}}


def rat(**changes):
    value={"class":"rat","bbox":[100,100,200,200],"score":0.95,"state":"unknown","health_ratio":None,"visibility":"visible"}
    value.update(changes)
    return value


class FieldCounterexamples(unittest.TestCase):
    def test_crop_crossing_is_ambiguous_not_fully_unobservable(self):
        s=state();s["parser_roi"]=[250,250,750,750]
        s["objects"][0]["bbox"]=[311.365,221.761,392.727,356.813]
        known,hidden,ambiguous=reference(s)
        self.assertFalse(known);self.assertFalse(hidden);self.assertEqual(len(ambiguous),1)
        s["objects"][0]["bbox"]=[0,0,100,100]
        known,hidden,ambiguous=reference(s)
        self.assertFalse(known);self.assertEqual(len(hidden),1);self.assertFalse(ambiguous)

    def test_unknown_and_missing_are_not_successes(self):
        a=score_sample(state(),result([rat(visibility="unknown")]))
        self.assertEqual(a["tp"],1);self.assertEqual(a["state_correct"],0)
        a=score_sample(state(),result([]))
        self.assertEqual(a["reference_count"],1);self.assertEqual(a["tp"],0)
        a=score_sample(state(),None)
        self.assertFalse(a["parsed"]);self.assertEqual(a["state_correct"],0)

    def test_wrong_class_bad_location_and_duplicate(self):
        a=score_sample(state(),result([rat(**{"class":"apple_drop"})]))
        self.assertEqual(a["class_correct"],0);self.assertEqual(a["tp"],0)
        a=score_sample(state(),result([rat(bbox=[190,100,290,200])]))
        self.assertEqual(a["localization_good"],0);self.assertEqual(a["tp"],0)
        a=score_sample(state(),result([rat(),rat()]))
        self.assertEqual(a["tp"],1);self.assertEqual(a["prediction_count"],2)

    def test_false_death_and_unobservable_health(self):
        a=score_sample(state(),result([rat(state="dead",health_ratio=0)]))
        self.assertEqual(a["false_dead"],1);self.assertEqual(a["unobservable_health_assertions"],1)

    def test_full_native_occlusion_is_unknown(self):
        s=state();s["objects"].append({"uid":1,"class":None,"bbox":[50,50,250,250],"depth":2})
        known,hidden,_=reference(s)
        self.assertFalse(known);self.assertEqual(len(hidden),1)
        a=score_sample(s,result([]));self.assertEqual(a["hidden_assertions"],0)
        a=score_sample(s,result([rat()]));self.assertEqual(a["hidden_assertions"],1)


if __name__=="__main__":
    unittest.main()
